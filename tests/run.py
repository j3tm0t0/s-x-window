#!/usr/bin/env python3
"""Xvfb の中でウィンドウマネージャを動かし、枠の絵柄と操作を調べる。使い方: run.py <s-x-window のパス> [試験の名前...]"""
import atexit
import fcntl
import os
import pty
import pwd
import select
import shlex
import shutil
import signal
import stat
import struct
import subprocess
import sys
import tempfile
import termios
import threading
import time
import traceback

from Xlib import XK, X, Xatom, Xutil, display, error
from Xlib.ext import shape, xtest
from Xlib.protocol import event

WM = os.path.abspath(sys.argv[1])
K, D, L, W, G = (3, 3, 3), (0x75, 0x7C, 0x7C), (0xAA, 0xB9, 0xB9), (0xDE, 0xEE, 0xEE), (3, 0xEE, 3)
NAMES = {K: "K", D: "D", L: "L", W: "W", G: "G"}


# /tmp にあるアプリは、画面の登録に書かれない。ほかの利用者が書き換えられないところに置く
tempfile.tempdir = tempfile.mkdtemp(prefix=".sxw-test-", dir=pwd.getpwuid(os.getuid()).pw_dir)
atexit.register(shutil.rmtree, tempfile.tempdir, True)

ORIGINAL_CONF = os.path.join(tempfile.mkdtemp(), "config")
with open(ORIGINAL_CONF, "w") as f:
    f.write("maximize-beside-icons no\n")

# 試験を動かしている機械の logind に、電源ボタンの処理を止めさせない
FAKE_BIN = tempfile.mkdtemp()
with open(FAKE_BIN + "/systemd-inhibit", "w") as f:
    f.write('#!/bin/sh\nwhile [ "${1#--}" != "$1" ]; do shift; done\nPATH=$PATH:/usr/bin:/bin exec "$@"\n')
with open(FAKE_BIN + "/systemctl", "w") as f:      # 試験の誤りで、動かしている機械をスリープさせない
    f.write("#!/bin/sh\nexit 0\n")
with open(FAKE_BIN + "/state", "w") as f:          # スリープに対応していない機械でも、対応しているとして確かめる
    f.write("freeze mem\n")
os.environ["SXW_POWER_STATE"] = FAKE_BIN + "/state"
for name in ("systemd-inhibit", "systemctl"):
    os.chmod(f"{FAKE_BIN}/{name}", 0o755)


def runnable(path):
    """偽のコマンドを実行できるか確かめる。noexec の一時ディレクトリでは、PATH の後ろの本物が動いてしまう"""
    if not os.access(path, os.X_OK):  # python -O でも確かめる
        raise RuntimeError(f"{path} を実行できない (noexec の可能性)")
    if os.pathsep in path:  # PATH で分かれてしまい、後ろの本物が動く
        raise RuntimeError(f"{path} に {os.pathsep} が含まれる")


for name in ("systemd-inhibit", "systemctl"):
    runnable(f"{FAKE_BIN}/{name}")

def rows(*labels):
    """メニューの項目の、上端からの位置。区切りも 1 行"""
    return {name: 16 * i + 10 for i, name in enumerate(labels)}


LOGO = rows("シェル情報", "メモリ情報", "ドライブトレイ", "画面状態の記憶", "クリップボード", "全クローズ", "", "再起動", "終了")
MACHINE = rows("文書編集", "コンソール", "文字選択", "電卓", "時計", "コントロールパネル", "アイコンメンテ", "ブラウザ")

class Session:
    def __init__(self, scale=1, size="768x512", wm_args=(), start=True, server=()):
        r, w = os.pipe()
        self.xvfb = subprocess.Popen(["Xvfb", "-displayfd", str(w), "-screen", "0", size + "x24", "-nolisten", "tcp", *server],
                                     pass_fds=[w], stderr=subprocess.DEVNULL)
        os.close(w)
        self.name = ":" + os.fdopen(r).readline().strip()
        self.s = scale
        self.d = display.Display(self.name)
        self.root = self.d.screen().root
        self.wm_args = list(wm_args)
        self.wm = None
        self.wm_env = None
        self.wm_path = WM
        self.procs = []
        if start:
            self.start_wm()

    def env(self):
        return dict(os.environ, PATH=FAKE_BIN + ":" + os.environ["PATH"], DISPLAY=self.name, LC_ALL="C.UTF-8", HOME="/nonexistent", XDG_CONFIG_HOME="/nonexistent", XDG_STATE_HOME="/nonexistent")

    def start_wm(self, *extra):
        self.log = tempfile.TemporaryFile("w+")
        env = self.wm_env or self.env()
        # 設定ファイルを読む試験でなければ、最大化はオリジナルと同じく画面いっぱいにして確かめる
        orig = ["-config", ORIGINAL_CONF] if env.get("XDG_CONFIG_HOME") == "/nonexistent" and "-config" not in self.wm_args else []
        wm = subprocess.Popen([self.wm_path, *(["-scale", str(self.s)] if self.s else []), *orig, *self.wm_args, *extra], env=env, stderr=self.log)
        atom = self.d.intern_atom("WM_S0")
        wait(lambda: self.d.get_selection_owner(atom) != X.NONE, "WM が起動しない")
        self.settle(0.3)
        assert wm.poll() is None, "WM がすぐに終了した"
        self.wm = wm

    def run(self, *cmd):
        p = subprocess.Popen(cmd, env=self.env(), stderr=subprocess.DEVNULL)
        self.procs.append(p)
        return p

    def settle(self, t=0.12):
        self.d.sync()
        time.sleep(t)
        self.d.sync()

    def close(self):
        for p in self.procs:
            p.kill()
            p.wait()
        code = None
        if self.wm:
            if self.wm.poll() is None:
                self.wm.send_signal(signal.SIGTERM)
            code = self.wm.wait(10)
            self.log.seek(0)
            # WM から開いたアプリを、試験が切断したとき
            err = "".join(x for x in self.log if "KillClient" not in x and "explicit kill" not in x).strip()
        self.d.close()
        self.xvfb.kill()
        self.xvfb.wait()
        if self.wm:
            assert code == 0, f"WM の終了コードが {code}\n{err}"
            assert not err, "WM がエラーを出した:\n" + err

    # アプリのウィンドウ

    def window(self, w=200, h=100, title="test", fixed=False, dialog=None, pos=None, delete=False, motif=None,
               d=None, **hints):
        d = d or self.d
        win = d.screen().root.create_window(*(pos or (0, 0)), w, h, 0, X.CopyFromParent, background_pixel=0xFF0000,
                                            event_mask=X.StructureNotifyMask | X.FocusChangeMask | X.ButtonPressMask)
        win.change_property(d.intern_atom("_NET_WM_NAME"), d.intern_atom("UTF8_STRING"), 8, title.encode())
        h_ = dict(flags=0, **hints)
        if fixed:
            h_.update(min_width=w, max_width=w, min_height=h, max_height=h)
            h_["flags"] |= Xutil.PMinSize | Xutil.PMaxSize
        if pos:
            h_["flags"] |= Xutil.USPosition
        if "width_inc" in hints:
            h_["flags"] |= Xutil.PResizeInc
        if "base_width" in hints:
            h_["flags"] |= Xutil.PBaseSize
        if "win_gravity" in hints:
            h_["flags"] |= Xutil.PWinGravity
        win.set_wm_normal_hints(h_)
        if dialog:
            win.set_wm_transient_for(dialog)
        if delete:
            win.set_wm_protocols([d.intern_atom("WM_DELETE_WINDOW")])
        if motif is not None:
            a = d.intern_atom("_MOTIF_WM_HINTS")
            win.change_property(a, a, 32, [2, 0, motif, 0, 0])
        win.map()
        d.sync()
        self.settle()
        return win

    def frame(self, win):
        """枠の (x, y, 幅, 高さ)。枠は root の直下のウィンドウ"""
        w = self.frame_window(win)
        g = w.get_geometry()
        return g.x, g.y, g.width, g.height

    def frame_window(self, win):
        w = self.d.create_resource_object("window", win.id)
        while True:
            p = w.query_tree().parent
            if p == self.root:
                return w
            w = p

    def stack(self, *wins):
        """渡したウィンドウを、後ろから前の順に並べて返す"""
        order = [c.id for c in self.root.query_tree().children]
        return sorted(wins, key=lambda w: order.index(self.frame_window(w).id))

    def focus(self):
        f = self.d.get_input_focus().focus
        return f.id if hasattr(f, "id") else f

    # 操作

    def move(self, x, y):
        xtest.fake_input(self.d, X.MotionNotify, x=x, y=y)
        self.settle(0.03)

    def press(self, b=1):
        xtest.fake_input(self.d, X.ButtonPress, b)
        self.settle(0.05)

    def release(self, b=1):
        xtest.fake_input(self.d, X.ButtonRelease, b)
        self.settle()

    def click(self, x, y, b=1):
        self.move(x, y)
        self.press(b)
        self.release(b)

    def double(self):
        for kind in (X.ButtonPress, X.ButtonRelease) * 2:
            xtest.fake_input(self.d, kind, 1)
        self.settle(0.3)

    def drag(self, x0, y0, x1, y1):
        self.move(x0, y0)
        self.press()
        self.move((x0 + x1) // 2, (y0 + y1) // 2)
        self.move(x1, y1)
        self.release()

    def key(self, *names, hold=None):
        """names を順に押し、逆の順に離す。hold を渡すと、最後のキーだけを離した状態で呼ぶ"""
        codes = [self.d.keysym_to_keycode(XK.string_to_keysym(n)) for n in names]
        for c in codes:
            xtest.fake_input(self.d, X.KeyPress, c)
        xtest.fake_input(self.d, X.KeyRelease, codes[-1])
        self.settle()
        if hold:
            hold()
        for c in reversed(codes[:-1]):
            xtest.fake_input(self.d, X.KeyRelease, c)
        self.settle()

    def press_menu(self, x, y, dy):
        """(x, y) を右クリックし、メニューの上端から dy の位置の項目を選ぶ。単位は論理ドット"""
        s = self.s
        self.move(x * s, y * s)
        n = len(self.root.query_tree().children)
        self.press(3)
        wait(lambda: len(self.root.query_tree().children) > n, "メニューが開かない")
        mx, my, _, _ = menu_rect(self)
        self.move(mx + 20 * s, my + dy * s)
        self.release(3)

    # 画面

    def grab(self):
        g = self.root.get_geometry()
        self.sw, self.sh = g.width, g.height
        self.img = self.root.get_image(0, 0, g.width, g.height, X.ZPixmap, 0xFFFFFFFF).data

    def px(self, x, y):
        i = (y * self.sw + x) * 4
        b, g, r = self.img[i:i + 3]
        return r, g, b

    def save(self, path):
        from PIL import Image
        self.grab()
        Image.frombytes("RGB", (self.sw, self.sh), bytes(self.img), "raw", "BGRX").save(path)

    def check(self, ox, oy, rects):
        """(色, x0, y0, x1, y1) の並びが画面と合うか。座標は論理ドット、両端を含む"""
        self.move(self.root.get_geometry().width - 1, self.root.get_geometry().height - 1)
        self.grab()
        s = self.s
        for c, x0, y0, x1, y1 in rects:
            for y in range(oy + y0 * s, oy + (y1 + 1) * s):
                for x in range(ox + x0 * s, ox + (x1 + 1) * s):
                    got = self.px(x, y)
                    assert got == c, (f"({x0},{y0})-({x1},{y1}) は {NAMES.get(c, c)} のはずが、"
                                      f"({(x - ox) / s:g},{(y - oy) / s:g}) が {NAMES.get(got, got)}")


def wait(cond, msg, t=10):
    end = time.time() + t
    while not cond():
        assert time.time() < end, msg() if callable(msg) else msg
        time.sleep(0.05)


def eq(a, b):
    assert a == b, f"{a!r} != {b!r}"


# docs/spec.md の表

def title_rects(w, p, q, active):
    t = W if active else D
    r = [(K, 0, 0, w - 1, 0), (W, 1, 1, w - 2, 1), (W, 1, 2, w - 3, 2), (D, w - 2, 2, w - 2, 2), (W, 1, 3, 1, 19),
         (W, 2, 3, 2, 18), (D, 2, 19, 2, 19), (D, 3, 3, p - 1, 19), (D, p, 3, w - 2, 3), (D, q + 1, 4, w - 18, 19),
         (K, 0, 20, p, 20), (K, q + 1, 20, w - 1, 20), (L, 1, 21, 1, 21), (K, 2, 21, w - 1, 21), (K, 0, 1, 0, 21),
         (K, w - 1, 1, w - 1, 21), (K, p, 4, q - 1, 4), (K, p, 5, p, 20), (D, p + 1, 5, q - 2, 5),
         (D, p + 1, 6, p + 1, 20), (t, p + 2, 6, q - 2, 6), (L, p + 2, 20, q, 20), (L, q - 1, 5, q - 1, 19),
         (W, q, 5, q, 19)]
    if active:
        x = w - 17
        r += [(W, x, 5, x + 11, 5), (W, x, 5, x, 16), (D, x, 17, x + 12, 17), (D, x + 12, 5, x + 12, 17),
              (K, x, 18, x + 13, 18), (K, x + 13, 5, x + 13, 18)]
        for i in range(8):
            r += [(K, x + 2 + i, 8 + i, x + 2 + i, 8 + i), (K, x + 9 - i, 8 + i, x + 9 - i, 8 + i)]
    else:
        r += [(D, w - 18, 3, w - 2, 19)]
    return r


def bar_rects(w, y):
    return [(W, 1, y, w - 22, y), (W, 1, y + 15, w - 22, y + 15), (W, 1, y, 1, y + 15), (W, w - 22, y, w - 22, y + 15),
            (L, 2, y + 1, 2, y + 14), (D, 3, y + 1, 3, y + 14), (D, 3, y + 1, w - 23, y + 2),
            (K, 1, y + 16, w - 22, y + 17), (K, 0, y + 18, w - 1, y + 18), (K, w - 21, y, w - 20, y + 17),
            (K, 0, y, 0, y + 18), (K, w - 1, y, w - 1, y + 18), (W, w - 19, y, w - 2, y), (W, w - 19, y, w - 19, y + 16),
            (D, w - 19, y + 17, w - 2, y + 17), (D, w - 2, y + 1, w - 2, y + 17)]


def dialog_rects(w, h):
    return [(K, 0, 0, w - 2, 0), (K, 0, 0, 0, h - 2), (W, 1, 1, w - 3, 1), (W, 1, 1, 1, h - 4), (L, 2, 2, w - 3, 3),
            (L, 2, 2, 2, h - 5), (L, w - 3, 2, w - 3, h - 5), (D, 3, 19, w - 5, 19), (K, 3, 20, w - 5, 21),
            (L, w - 4, 19, w - 4, 19), (K, 3, 22, 3, h - 5), (D, 4, 22, w - 5, 22), (D, 4, 22, 4, h - 5),
            (W, w - 4, 20, w - 4, h - 5), (W, 1, h - 4, w - 4, h - 4), (L, w - 3, h - 4, w - 3, h - 4),
            (D, 1, h - 3, w - 3, h - 3), (K, w - 2, 1, w - 1, h - 1), (K, 0, h - 2, w - 1, h - 2),
            (K, 1, h - 1, w - 1, h - 1)]


# 試験

TESTS = []


def test(*scales):
    def deco(f):
        for s in scales or (1,):
            TESTS.append((f"{f.__name__}@{s}", f, s))
        return f
    return deco


@test(1, 2, 3)
def normal_frame(t):
    s = t.s
    back = t.window(240 * s, 30 * s, "うしろ")
    win = t.window(300 * s, 60 * s, "日本語のタイトル ABC")
    x, y, w, h = t.frame(win)
    eq((w, h), (302 * s, (22 + 60 + 19) * s))
    t.check(x, y, title_rects(302, 58, 302 - 64, True) + bar_rects(302, 82) + [((255, 0, 0), 1, 22, 300, 81)])
    t.grab()
    ink = sum(t.px(x + i * s, y + j * s) == K for i in range(62, 234) for j in range(7, 19))
    assert ink > 200, f"タイトルの文字が少ない ({ink})"
    bx, by, bw, _ = t.frame(back)
    eq((x - bx, y - by), (32 * s, 32 * s))
    t.check(bx, by, title_rects(242, 58, 242 - 64, False)[:4])


@test(1, 2)
def odd_width(t):
    """倍率で割り切れない幅でも、右端がずれない"""
    win = t.window(301, 101, "odd")
    x, y, w, h = t.frame(win)
    eq((w, h), (301 + 2 * t.s, 101 + 41 * t.s))
    lw = w // t.s
    right = x + w - lw * t.s
    t.check(right, y, [(K, lw - 1, 0, lw - 1, 21), (K, lw - 4, 5, lw - 4, 18), (W, lw - 17, 5, lw - 17, 16)])
    t.check(x, y, [(K, 0, 0, 0, 21), (W, 1, 1, 3, 1)])


@test(1, 2)
def fixed_and_dialog(t):
    s = t.s
    fixed = t.window(200 * s, 50 * s, "固定", fixed=True)
    x, y, w, h = t.frame(fixed)
    eq((w, h), (202 * s, 73 * s))
    t.check(x, y, title_rects(202, 9, 202 - 25, True) + [(K, 0, 72, 201, 72)])
    dlg = t.window(120 * s, 40 * s, "確認", fixed=True, dialog=fixed)
    x2, y2, w2, h2 = t.frame(dlg)
    eq((w2, h2), (129 * s, 67 * s))
    t.check(x2, y2, dialog_rects(129, 67))
    def ink():
        t.grab()
        return {t.px(x2 + i * s, y2 + j * s) for i in range(40, 90) for j in range(4, 16)}
    eq(ink(), {K, L})
    t.click(x + 20 * s, y + 10 * s)          # 親をアクティブにすると、ダイアログの文字は D になる
    eq(ink(), {D, L})
    assert abs(x2 + w2 // 2 - x - w // 2) <= 1
    t.drag(x2 + 30 * s, y2 + 10 * s, x2 + 80 * s, y2 + 50 * s)
    eq(t.frame(dlg)[:2], (x2 + 50 * s, y2 + 40 * s))


@test(1, 2)
def move_window(t):
    s = t.s
    win = t.window(200 * s, 80 * s)
    x, y, w, h = t.frame(win)
    t.move(x + 20 * s, y + 10 * s)
    t.press()
    t.move(x + 70 * s, y + 60 * s)
    eq(t.frame(win)[:2], (x, y))          # 離すまで動かない
    t.grab()
    eq([t.px(x + 50 * s + i * 4 * s, y + 50 * s + h - s) == K for i in range(6)], [True, False] * 3)
    t.release()
    eq(t.frame(win), (x + 50 * s, y + 50 * s, w, h))


@test(1, 2)
def resize_window(t):
    s = t.s
    win = t.window(200 * s, 80 * s)
    x, y, w, h = t.frame(win)
    bx, by = x + w - 10 * s, y + h - 10 * s
    t.drag(bx, by, bx + 60 * s, by + 30 * s)
    eq(t.frame(win), (x, y, w + 60 * s, h + 30 * s))
    g = win.get_geometry()
    eq((g.width, g.height), (260 * s, 110 * s))
    t.drag(bx + 60 * s, by + 30 * s, x - 300, y - 300)   # 小さくしすぎない
    assert t.frame(win)[2] >= 64 * s


@test()
def resize_increment(t):
    win = t.window(200, 80, width_inc=7, height_inc=13, base_width=4, base_height=2)
    x, y, w, h = t.frame(win)
    t.drag(x + w - 10, y + h - 10, x + w + 43, y + h + 41)
    g = win.get_geometry()
    eq(((g.width - 4) % 7, (g.height - 2) % 13), (0, 0))
    assert g.width > 200


@test(1, 2)
def maximize(t):
    s = t.s
    win = t.window(200 * s, 80 * s)
    old = x, y, w, h = t.frame(win)
    t.move(x + w - 10 * s, y + h - 10 * s)
    t.double()
    full = t.root.get_geometry()
    eq(t.frame(win), (0, 0, full.width, full.height))
    t.move(full.width - 10 * s, full.height - 10 * s)
    t.double()
    eq(t.frame(win), old)


@test()
def click_to_raise(t):
    a = t.window(200, 100, "a", pos=(100, 100))
    b = t.window(200, 100, "b", pos=(200, 150))
    eq(t.stack(a, b), [a, b])
    eq(t.focus(), b.id)
    while t.d.pending_events():
        t.d.next_event()
    t.click(150, 170)                      # a の中身
    eq(t.stack(a, b), [b, a])
    eq(t.focus(), a.id)
    got = [t.d.next_event().type for _ in range(t.d.pending_events())]
    assert X.ButtonPress in got, "最初のクリックがアプリに届いていない"
    t.click(700, 480)                      # 背景
    eq(t.focus(), a.id)


@test()
def dialog_above_parent(t):
    a = t.window(200, 100, "a", pos=(100, 100))
    dlg = t.window(80, 40, "dlg", fixed=True, dialog=a, pos=(150, 150))
    b = t.window(200, 100, "b", pos=(400, 100))
    t.click(110, 130)
    eq(t.stack(a, b, dlg), [b, a, dlg])
    dlg.configure(stack_mode=X.Below)       # 親も一緒に下がる
    t.settle()
    eq(t.stack(a, b, dlg), [a, dlg, b])
    eq(t.focus(), b.id)


@test()
def modeless_and_modal(t):
    a = t.window(300, 200, "a", pos=(100, 100))
    find = t.window(80, 40, "検索", fixed=True, dialog=a, pos=(250, 150))
    eq(t.focus(), find.id)
    t.click(120, 250)                       # モードレスな子があっても、親に入力できる
    eq(t.focus(), a.id)
    eq(t.stack(a, find), [a, find])
    x, y, w, h = t.frame(a)
    t.check(x, y, title_rects(302, 58, 302 - 64, True)[-16:])
    modal = t.d.screen().root.create_window(300, 200, 80, 40, 0, X.CopyFromParent)
    state = t.d.intern_atom("_NET_WM_STATE")
    modal.change_property(state, Xatom.ATOM, 32, [t.d.intern_atom("_NET_WM_STATE_MODAL")])
    modal.set_wm_transient_for(a)
    modal.map()
    t.settle()
    while t.d.pending_events():
        t.d.next_event()
    t.click(120, 250)
    eq(t.focus(), modal.id)
    assert not any(e.type == X.ButtonPress for e in (t.d.next_event() for _ in range(t.d.pending_events())))
    t.click(120, 250)                       # ポインタが固まらない
    t.drag(200, 110, 300, 200)              # 親の枠も動かせない
    eq(t.frame(a)[:2], (100, 100))
    modal.destroy()
    t.settle()
    t.click(120, 250)
    eq(t.focus(), a.id)
    find.destroy()                          # アクティブでないウィンドウが消えても変わらない
    t.settle()
    eq(t.focus(), a.id)


@test()
def transient_for_own_frame(t):
    a = t.window(200, 100, "a")
    a.set_wm_transient_for(t.frame_window(a))
    t.settle()
    b = t.window(200, 100, "b")
    eq(t.focus(), b.id)


@test()
def group_modal(t):
    def make(x, modal):
        w = t.root.create_window(x, 100, 150, 80, 0, X.CopyFromParent)
        w.set_wm_hints(flags=Xutil.WindowGroupHint, window_group=leader)
        w.set_wm_normal_hints(flags=Xutil.USPosition)
        if modal:
            w.change_property(t.d.intern_atom("_NET_WM_STATE"), Xatom.ATOM, 32, [t.d.intern_atom("_NET_WM_STATE_MODAL")])
        w.map()
        t.settle()
        return w
    leader = t.root.create_window(0, 0, 1, 1, 0, X.CopyFromParent)
    a, m = make(100, False), make(150, True)
    other = t.window(150, 80, "other", pos=(500, 100))
    t.click(110, 150)
    eq(t.focus(), m.id)
    eq(t.stack(a, m, other), [other, a, m])
    t.click(510, 150)
    eq(t.focus(), other.id)
    t.click(110, 150)
    m.configure(stack_mode=X.Below)         # 遮られるウィンドウも一緒に下がる
    t.settle()
    eq(t.stack(a, m, other), [a, m, other])
    eq(t.focus(), other.id)
    other.destroy()
    m.set_wm_hints(flags=Xutil.WindowGroupHint | Xutil.InputHint, window_group=leader, input=0)
    t.settle()
    t.click(110, 150)
    assert t.focus() not in (a.id, m.id), "モーダルなウィンドウに遮られたウィンドウにフォーカスが移った"


@test()
def panels(t):
    def typed(kind, x, y, w, h):
        win = t.root.create_window(x, y, w, h, 0, X.CopyFromParent, event_mask=X.ButtonPressMask)
        win.change_property(t.d.intern_atom("_NET_WM_WINDOW_TYPE"), Xatom.ATOM, 32,
                            [t.d.intern_atom("_NET_WM_WINDOW_TYPE_" + kind)])
        win.set_wm_normal_hints(flags=Xutil.USPosition)
        win.map()
        t.settle()
        return win
    a = t.window(200, 100, "a", pos=(100, 100))
    dock = typed("DOCK", 0, 480, 768, 32)
    desk = typed("DESKTOP", 0, 0, 768, 512)
    b = t.window(200, 100, "b", pos=(400, 100))
    eq(t.stack(a, b, dock, desk), [desk, a, b, dock])
    t.click(50, 50)
    t.click(400, 500)
    eq(t.focus(), b.id)
    eq(t.stack(a, b, dock, desk), [desk, a, b, dock])
    eq(t.frame(desk), (0, 0, 768, 512))
    for w in (a, b):
        w.destroy()
    t.settle()
    assert t.focus() not in (dock.id, desk.id)


@test()
def thin_window(t):
    win = t.window(20, 40, "thin")
    x, y, w, h = t.frame(win)
    eq(w, 22)
    t.window(100, 40, "x")


@test()
def size_hints(t):
    win = t.window(300, 80, width_inc=8, base_width=0, height_inc=1, base_height=0)
    win.set_wm_normal_hints(flags=Xutil.PMinSize | Xutil.PMaxSize | Xutil.PBaseSize | Xutil.PResizeInc, min_width=100,
                            min_height=50, max_width=500, max_height=300, base_width=0, base_height=0, width_inc=8,
                            height_inc=1)
    t.settle()
    x, y, w, h = t.frame(win)
    t.drag(x + w - 10, y + h - 10, x, y)
    g = win.get_geometry()
    eq((g.width, g.height), (104, 50))
    x, y, w, h = t.frame(win)
    t.move(x + w - 10, y + h - 10)
    t.double()
    g = win.get_geometry()
    eq((g.width, g.height), (500, 300))


@test()
def quick_remap(t):
    win = t.window(200, 100, "q")
    for _ in range(5):
        win.unmap()
        win.map()
        t.d.flush()
    t.settle(0.4)
    assert win.query_tree().parent != t.root
    eq(win.get_attributes().map_state, X.IsViewable)
    # 開いた直後の取り下げ。本物の UnmapNotify は届かない
    w = t.root.create_window(0, 0, 50, 50, 0, X.CopyFromParent)
    w.map()
    t.settle()
    t.root.send_event(event.UnmapNotify(window=w, event=t.root, from_configure=0),
                      event_mask=X.SubstructureRedirectMask | X.SubstructureNotifyMask)
    t.settle()
    eq((w.query_tree().parent, w.get_attributes().map_state), (t.root, X.IsUnmapped))


@test()
def selection_version(t):
    w = t.root.create_window(0, 0, 1, 1, 0, X.CopyFromParent)
    version, prop = t.d.intern_atom("VERSION"), t.d.intern_atom("ANSWER")
    for target, want in ((version, prop), (t.d.intern_atom("NO_SUCH"), X.NONE)):
        w.convert_selection(t.d.intern_atom("WM_S0"), target, prop, X.CurrentTime)
        t.settle()
        ev = [e for e in (t.d.next_event() for _ in range(t.d.pending_events())) if e.type == X.SelectionNotify]
        eq([getattr(e.property, "id", e.property) for e in ev], [want])
    eq(list(w.get_full_property(prop, X.AnyPropertyType).value), [2, 0])


@test()
def restore_respects_new_hints(t):
    win = t.window(200, 100, "r")
    x, y, w, h = t.frame(win)
    t.move(x + w - 10, y + h - 10)
    t.double()
    win.set_wm_normal_hints(flags=Xutil.PMinSize, min_width=300, min_height=150)
    t.move(758, 502)
    t.double()
    eq(t.frame(win), (x, y, 302, 191))


@test()
def nested_modal(t):
    modal = t.d.intern_atom("_NET_WM_STATE_MODAL")
    def make(x, **kw):
        w = t.root.create_window(x, 100, 100, 80, 0, X.CopyFromParent)
        w.set_wm_hints(flags=Xutil.WindowGroupHint, window_group=kw.get("group", 0))
        w.set_wm_normal_hints(flags=Xutil.USPosition)
        if kw.get("parent"):
            w.set_wm_transient_for(kw["parent"])
        if kw.get("modal"):
            w.change_property(t.d.intern_atom("_NET_WM_STATE"), Xatom.ATOM, 32, [modal])
        w.map()
        t.settle()
        return w
    a = make(50, group=t.root)
    b = make(250, group=t.root, modal=True)
    c = make(450, parent=b, modal=True)
    t.click(100, 150)
    eq(t.focus(), c.id)


@test()
def hints_change_while_shown(t):
    win = t.window(200, 100, "h")
    back = t.window(200, 100, "back")
    win.set_wm_normal_hints(flags=Xutil.PMinSize, min_width=300, min_height=50)
    t.settle()
    eq(win.get_geometry().width, 300)
    back.set_wm_hints(flags=Xutil.InputHint, input=0)
    t.settle()
    assert t.focus() not in (back.id, win.id)
    back.set_wm_hints(flags=Xutil.InputHint, input=1)
    t.settle()
    eq(t.focus(), back.id)


@test()
def panel_position(t):
    for kind, flags in (("DOCK", 0), ("DOCK", Xutil.PPosition)):
        win = t.root.create_window(0, 0, 768, 32, 0, X.CopyFromParent)
        win.change_property(t.d.intern_atom("_NET_WM_WINDOW_TYPE"), Xatom.ATOM, 32,
                            [t.d.intern_atom("_NET_WM_WINDOW_TYPE_" + kind)])
        win.set_wm_normal_hints(flags=flags)
        win.map()
        t.settle()
        eq(t.frame(win), (0, 0, 768, 32))


@test()
def splash_can_be_covered(t):
    a = t.window(300, 200, "a", pos=(200, 100))
    s = t.root.create_window(0, 0, 200, 100, 0, X.CopyFromParent)
    s.change_property(t.d.intern_atom("_NET_WM_WINDOW_TYPE"), Xatom.ATOM, 32,
                      [t.d.intern_atom("_NET_WM_WINDOW_TYPE_SPLASH")])
    s.map()
    t.settle()
    eq(t.frame(s)[:2], (284, 206))
    eq((t.stack(a, s), t.focus()), ([a, s], a.id))
    t.click(210, 130)
    eq((t.stack(a, s), t.focus()), ([s, a], a.id))


@test()
def popup_stays_on_top(t):
    t.window(300, 200, "a", pos=(100, 100))
    menu = t.root.create_window(150, 150, 100, 100, 0, X.CopyFromParent, override_redirect=1, background_pixel=0xFF00)
    menu.map()
    b = t.window(300, 200, "b", pos=(120, 120))
    b.destroy()
    t.settle()
    t.window(300, 200, "c", pos=(120, 120))
    eq(t.root.query_tree().children[-1].id, menu.id)


@test()
def huge_hints(t):
    win = t.window(200, 100, "huge")
    win.set_wm_normal_hints(flags=Xutil.PMinSize, min_width=2**31 - 1, min_height=100)
    t.settle()
    t.window(100, 100, "next")


@test()
def no_key_leak(t):
    """キー入力を受け取れるウィンドウがないとき、ポインタの下のアプリにも届かない"""
    win = t.root.create_window(100, 100, 200, 100, 0, X.CopyFromParent, event_mask=X.KeyPressMask)
    win.set_wm_hints(flags=Xutil.InputHint, input=0)
    win.set_wm_normal_hints(flags=Xutil.USPosition)
    win.map()
    t.settle()
    t.move(150, 170)
    while t.d.pending_events():
        t.d.next_event()
    code = t.d.keysym_to_keycode(ord("a"))
    xtest.fake_input(t.d, X.KeyPress, code)
    xtest.fake_input(t.d, X.KeyRelease, code)
    t.settle()
    assert not any(e.type == X.KeyPress for e in (t.d.next_event() for _ in range(t.d.pending_events())))


@test()
def hints_change_while_dragging(t):
    win = t.window(200, 100, "d")
    x, y, w, h = t.frame(win)
    t.move(x + 20, y + 10)
    t.press()
    t.move(x + 60, y + 40)
    win.set_wm_normal_hints(flags=Xutil.PMinSize, min_width=300, min_height=50)
    t.settle()
    t.release()
    eq(t.frame(win), (x + 40, y + 30, 302, 141))


@test()
def parent_of_modal_dies(t):
    def make(x, parent=None):
        w = t.root.create_window(x, 100, 150, 80, 0, X.CopyFromParent)
        w.set_wm_hints(flags=Xutil.WindowGroupHint, window_group=t.root)
        w.set_wm_normal_hints(flags=Xutil.USPosition)
        if parent:
            w.set_wm_transient_for(parent)
            w.change_property(t.d.intern_atom("_NET_WM_STATE"), Xatom.ATOM, 32, [t.d.intern_atom("_NET_WM_STATE_MODAL")])
        w.map()
        t.settle()
        return w
    a, b = make(50), make(250)
    m = make(450, a)
    t.click(260, 150)
    eq(t.focus(), b.id)
    a.destroy()                             # 親が閉じたモーダルは、どのウィンドウも遮らない
    t.settle()
    eq(t.focus(), b.id)
    t.click(460, 110)
    eq(t.focus(), m.id)
    t.click(260, 150)
    eq(t.focus(), b.id)


@test()
def release_keeps_layers(t):
    dock = t.root.create_window(0, 480, 768, 32, 0, X.CopyFromParent)
    dock.change_property(t.d.intern_atom("_NET_WM_WINDOW_TYPE"), Xatom.ATOM, 32,
                         [t.d.intern_atom("_NET_WM_WINDOW_TYPE_DOCK")])
    dock.map()
    t.settle()
    a = t.window(200, 100, "a")
    t.wm.send_signal(signal.SIGTERM)
    eq(t.wm.wait(10), 0)
    order = [c.id for c in t.root.query_tree().children]
    assert order.index(a.id) < order.index(dock.id)


@test()
def auto_scale(t):
    for dpi, xft, want in ((96, None, 1), (220, None, 2), (220, 96, 2), (96, 192, 2)):
        u = Session(scale=0, size="1920x1280", start=False)
        # Xvfb は、モニターの寸法にいつも 96 dpi の値を入れる。寸法の分かるモニターを足しておく
        mm = round(1920 * 25.4 / dpi)
        subprocess.run(["xrandr", "--setmonitor", "eDP-1", f"1920/{mm}x1280/{mm * 2 // 3}+0+0", "screen"], env=u.env(),
                       check=True, stdout=subprocess.DEVNULL)
        if xft:
            u.root.change_property(u.d.intern_atom("RESOURCE_MANAGER"), Xatom.STRING, 8, f"Xft.dpi:\t{xft}\n".encode())
            u.settle()
        try:
            u.start_wm()
            eq((dpi, xft, u.frame(u.window(200, 100))[2] - 200), (dpi, xft, 2 * want))
        finally:
            u.close()


@test()
def front_modal_wins(t):
    def make(x, group=None, parent=None, modal=False, deaf=False):
        w = t.root.create_window(x, 100, 120, 80, 0, X.CopyFromParent)
        w.set_wm_hints(flags=(Xutil.WindowGroupHint if group else 0) | (Xutil.InputHint if deaf else 0),
                       window_group=group or 0, input=0 if deaf else 1)
        w.set_wm_normal_hints(flags=Xutil.USPosition)
        if parent:
            w.set_wm_transient_for(parent)
        if modal:
            w.change_property(t.d.intern_atom("_NET_WM_STATE"), Xatom.ATOM, 32, [t.d.intern_atom("_NET_WM_STATE_MODAL")])
        w.map()
        t.settle()
        return w
    p = make(50, group=t.root)
    d = make(200, parent=p, modal=True)
    m = make(350, group=t.root, modal=True)
    other = make(500)
    t.click(60, 150)
    eq(t.stack(p, d, m, other), [other, p, d, m])
    eq(t.focus(), m.id)
    n = make(400, group=t.root, modal=True)  # 同じグループでは、後から開いたモーダルが優先される
    t.click(360, 110)
    eq(t.focus(), n.id)
    make(350, modal=True, deaf=True)        # 入力を受け取らないモーダル。ほかのアプリに入力させない
    assert t.focus() not in (p.id, d.id, m.id, other.id)


@test()
def fake_destroy(t):
    """ほかのアプリが作った偽の DestroyNotify で、ウィンドウを失わない"""
    win = t.window(200, 100, "alive")
    frame = t.frame_window(win)
    for ev in (event.DestroyNotify(window=win, event=frame),
               event.ReparentNotify(window=win, event=frame, parent=t.root, x=0, y=0, override=0)):
        frame.send_event(ev, event_mask=X.SubstructureNotifyMask)
        t.settle()
        eq(t.frame_window(win).id, frame.id)


@test()
def gravity_on_resize(t):
    win = t.window(100, 100, "se", pos=(400, 300), win_gravity=X.SouthEastGravity)
    x, y, w, h = t.frame(win)
    win.configure(width=200, height=150)
    t.settle()
    eq(t.frame(win), (x - 100, y - 50, w + 100, h + 50))


@test()
def gravity_on_hints(t):
    win = t.window(200, 100, "se", pos=(400, 300), win_gravity=X.SouthEastGravity)
    x, y, w, h = t.frame(win)
    win.set_wm_normal_hints(flags=Xutil.PMaxSize | Xutil.PWinGravity, max_width=150, max_height=80,
                            win_gravity=X.SouthEastGravity)
    t.settle()
    eq(t.frame(win), (x + 50, y + 20, w - 50, h - 20))


@test()
def base_size_as_minimum(t):
    win = t.root.create_window(0, 0, 320, 200, 0, X.CopyFromParent)
    win.set_wm_normal_hints(flags=Xutil.PBaseSize | Xutil.PMaxSize, base_width=320, base_height=200, max_width=320,
                            max_height=200)
    win.map()
    t.settle()
    eq(t.frame(win)[2:], (322, 223))


@test()
def huge_increment(t):
    win = t.root.create_window(0, 0, 100, 100, 0, X.CopyFromParent)
    win.set_wm_normal_hints(flags=Xutil.PBaseSize | Xutil.PMinSize | Xutil.PResizeInc, base_width=0, base_height=0,
                            min_width=100, min_height=50, width_inc=65536, height_inc=0x7fffffff)
    win.map()
    t.settle()
    g = win.get_geometry()
    eq((g.width, g.height), (100, 50))


@test()
def aspect(t):
    win = t.root.create_window(0, 0, 200, 100, 0, X.CopyFromParent)
    win.set_wm_normal_hints(flags=Xutil.PAspect, min_aspect={"num": 2, "denum": 1}, max_aspect={"num": 2, "denum": 1})
    win.map()
    t.settle()
    for w, h, want in ((400, 100, (200, 100)), (200, 300, (200, 100)), (300, 150, (300, 150))):
        win.configure(width=w, height=h)
        t.settle()
        g = win.get_geometry()
        eq((g.width, g.height), want)
    win.set_wm_normal_hints(flags=Xutil.PAspect | Xutil.PMaxSize, min_aspect={"num": 1, "denum": 1},
                            max_aspect={"num": 1, "denum": 1}, max_width=250, max_height=400)
    win.configure(width=400, height=400)
    t.settle()
    g = win.get_geometry()
    eq((g.width, g.height), (250, 250))
    win.set_wm_normal_hints(flags=Xutil.PAspect | Xutil.PMinSize, min_aspect={"num": 1, "denum": 1},
                            max_aspect={"num": 1, "denum": 1}, min_width=400, min_height=200)
    win.configure(width=400, height=300)    # 縮めると最小を下回るので、高さを伸ばす
    t.settle()
    g = win.get_geometry()
    eq((g.width, g.height), (400, 400))
    win.set_wm_normal_hints(flags=Xutil.PAspect | Xutil.PBaseSize, min_aspect={"num": 1, "denum": 1},
                            max_aspect={"num": 1, "denum": 1}, base_width=100, base_height=100)
    win.configure(width=100, height=300)    # PBaseSize を引くと幅が 0 になる
    t.settle()
    g = win.get_geometry()
    eq((g.width, g.height), (100, 100))
    win.set_wm_normal_hints(flags=Xutil.PAspect | Xutil.PBaseSize | Xutil.PMinSize | Xutil.PResizeInc,
                            min_aspect={"num": 1, "denum": 1}, max_aspect={"num": 1, "denum": 1}, base_width=100,
                            base_height=100, min_width=100, min_height=101, width_inc=10, height_inc=10)
    win.configure(width=100, height=150)
    t.settle()
    g = win.get_geometry()
    eq((g.width, g.height), (110, 110))


@test()
def keyboard_keeps_real_focus(t):
    """WM_TAKE_FOCUS に応えないアプリが閉じても、画面上のキーボードは元の入力先を変えない"""
    def deaf(x, take):
        w = t.root.create_window(x, 50, 100, 60, 0, X.CopyFromParent)
        w.set_wm_hints(flags=Xutil.InputHint, input=0)
        if take:
            w.set_wm_protocols([t.d.intern_atom("WM_TAKE_FOCUS")])
        w.map()
        t.settle()
        return w
    a = t.window(200, 100, "a", pos=(50, 200))
    b = deaf(300, True)
    deaf(450, False)
    eq(t.focus(), a.id)
    b.destroy()
    t.settle()
    eq(t.focus(), a.id)


@test()
def size_button_area(t):
    """サイズ変更ボタンの外側 (左の区切りと外周) では反応しない"""
    win = t.window(200, 100, "w", pos=(100, 100))
    at = t.frame(win)
    for x, y in ((100 + 202 - 20, 230), (100 + 201, 230), (292, 100 + 122 + 18)):
        t.move(x, y)
        t.double()
        eq(t.frame(win), at)
        time.sleep(0.5)
    t.move(100 + 202 - 19, 230)
    t.double()
    eq(t.frame(win)[:2], (0, 0))


@test()
def click_through(t):
    """クリックを受け取らないウィンドウの後ろを押せる。途中で変わっても、大きさが変わっても同じ"""
    below = t.window(200, 100, "below", pos=(100, 100))
    over = t.window(300, 300, "over", pos=(50, 50), motif=0)
    front = t.window(50, 50, "front", pos=(500, 300))
    over.shape_rectangles(shape.SO.Set, shape.SK.Input, 0, 0, 0, [])
    t.settle()
    t.click(200, 170)
    eq(t.focus(), below.id)
    t.click(520, 340)
    over.shape_mask(shape.SO.Set, shape.SK.Input, 0, 0, X.NONE)
    over.configure(width=350)
    t.settle()
    t.click(390, 340)
    eq(t.focus(), over.id)


@test()
def click_takes_focus_back(t):
    """ほかのアプリにフォーカスを取られた後、アクティブなウィンドウの中身を押すと戻り、アプリにも届く"""
    b = t.window(200, 100, "b", pos=(400, 100))
    a = t.window(200, 100, "a", pos=(100, 100))
    b.set_input_focus(X.RevertToParent, X.CurrentTime)
    t.settle()
    eq(t.focus(), b.id)
    while t.d.pending_events():
        t.d.next_event()
    t.click(200, 160)
    eq(t.focus(), a.id)
    eq(sum(e.type == X.ButtonPress for e in (t.d.next_event() for _ in range(t.d.pending_events()))), 1)


@test()
def click_takes_focus_back_after_hints(t):
    """フォーカスを取った側のヒントが変わっても、クリックで戻せる"""
    b = t.window(200, 100, "b", pos=(400, 100))
    a = t.window(200, 100, "a", pos=(100, 100))
    b.set_input_focus(X.RevertToParent, X.CurrentTime)
    t.settle()
    b.set_wm_hints(flags=Xutil.WindowGroupHint, window_group=b)
    t.settle()
    eq(t.focus(), b.id)
    t.click(200, 160)
    eq(t.focus(), a.id)


@test()
def narrower_frame_stays_reachable(t):
    win = t.window(200, 100, "w", pos=(100, 100))
    x, y, w, h = t.frame(win)
    win.configure(x=16 - w, y=100)
    t.settle()
    win.change_property(t.d.intern_atom("_MOTIF_WM_HINTS"), t.d.intern_atom("_MOTIF_WM_HINTS"), 32, [2, 0, 0, 0, 0])
    t.settle()
    x, y, w, h = t.frame(win)
    assert x + w >= 16, (x, w)


@test()
def aspect_drag(t):
    """破線と、ボタンを離した後の大きさが同じになる。縮めすぎても縦横比を保つ"""
    win = t.window(160, 90, "w", pos=(100, 100))
    win.set_wm_normal_hints(flags=Xutil.PAspect, min_aspect={"num": 16, "denum": 9}, max_aspect={"num": 16, "denum": 9})
    t.settle()
    x, y, w, h = t.frame(win)
    t.drag(x + w - 10, y + h - 10, x + w - 10 - 58, y + h - 10 + 10)
    g = win.get_geometry()
    eq((g.width, g.height), (102, 57))
    for _ in range(2):
        x, y, w, h = t.frame(win)
        t.move(x + w - 10, y + h - 10)
        t.double()
        time.sleep(0.5)
    g = win.get_geometry()
    eq((g.width, g.height), (102, 57))
    x, y, w, h = t.frame(win)
    t.drag(x + w - 10, y + h - 10, x + w - 10 - 150, y + h - 10 - 100)
    g = win.get_geometry()
    assert abs(g.width * 9 - g.height * 16) <= 16, (g.width, g.height)


@test()
def stops_while_busy(t):
    """イベントが途切れず届いていても、終了のシグナルで終わる"""
    t.window(200, 100, "w", pos=(100, 100))
    code = ("from Xlib import display, X\nd = display.Display()\nw = d.screen().root.create_window(0, 0, 9, 9, 0, X.CopyFromParent)\n"
            "w.map()\na = d.intern_atom('WM_NAME')\n"
            "while 1: w.change_property(a, 31, 8, b'x'); d.flush()")
    apps = [t.run("python3", "-c", code) for _ in range(3)]
    time.sleep(1)
    t.wm.terminate()
    eq(t.wm.wait(10), 0)
    for a in apps:
        a.kill()


@test()
def move_keeps_inner_focus(t):
    """タイトルを押しても、アプリの中の入力欄からフォーカスを外さない"""
    a = t.window(200, 100, "a", pos=(100, 100))
    field = a.create_window(10, 10, 50, 20, 0, X.CopyFromParent)
    field.map()
    t.settle()
    field.set_input_focus(X.RevertToParent, X.CurrentTime)
    t.settle()
    t.drag(200, 110, 240, 150)
    eq(t.frame(a)[:2], (140, 140))
    eq(t.focus(), field.id)


@test()
def deep_family(t):
    """親子が何段も続いていても、すぐ応答する"""
    top = t.window(200, 100, "top", pos=(50, 50))
    group = top
    for i in range(150):
        w = t.root.create_window(60, 60, 50, 50, 0, X.CopyFromParent)
        w.set_wm_transient_for(top)
        w.set_wm_hints(flags=Xutil.WindowGroupHint, window_group=group)
        w.map()
        top = w
    for i in range(5):
        w = t.root.create_window(60, 60, 50, 50, 0, X.CopyFromParent)
        w.set_wm_hints(flags=Xutil.WindowGroupHint, window_group=group)
        w.change_property(t.d.intern_atom("_NET_WM_STATE"), Xatom.ATOM, 32, [t.d.intern_atom("_NET_WM_STATE_MODAL")])
        w.map()
    start = time.time()
    wait(lambda: t.focus() == w.id, "最後のウィンドウがアクティブにならない", 20)
    took = time.time() - start
    assert took < 10, took


@test()
def click_asks_for_focus_again(t):
    """WM_TAKE_FOCUS に一度応えなかったアプリにも、クリックのたびに送り直す"""
    t.window(200, 100, "a", pos=(50, 200))
    w = t.root.create_window(300, 50, 100, 60, 0, X.CopyFromParent, event_mask=X.ButtonPressMask)
    w.set_wm_hints(flags=Xutil.InputHint, input=0)
    w.set_wm_protocols([t.d.intern_atom("WM_TAKE_FOCUS")])
    w.map()
    t.settle()

    def click():
        while t.d.pending_events():
            t.d.next_event()
        x, y, _, _ = t.frame(w)
        t.click(x + 50, y + 50)
        got = [t.d.next_event() for _ in range(t.d.pending_events())]
        return [sum(e.type == k for e in got) for k in (X.ButtonPress, X.ClientMessage)]
    eq(click(), [1, 1])
    w.set_input_focus(X.RevertToParent, X.CurrentTime)
    t.settle()
    eq(click(), [1, 0])


@test()
def maximum_lifted_while_maximized(t):
    win = t.window(200, 100, "w", pos=(100, 100))
    win.set_wm_normal_hints(flags=Xutil.PMaxSize, max_width=400, max_height=300)
    t.settle()
    x, y, w, h = t.frame(win)
    t.move(x + w - 10, y + h - 10)
    t.double()
    eq(win.get_geometry().width, 400)
    win.set_wm_normal_hints(flags=0)
    t.settle()
    eq(t.frame(win), (0, 0, 768, 512))


@test()
def selection_multiple(t):
    w = t.root.create_window(0, 0, 10, 10, 0, X.CopyFromParent)
    atom = t.d.intern_atom
    for name, kind in (("TIMESTAMP", Xatom.INTEGER), ("TARGETS", Xatom.ATOM)):
        w.convert_selection(atom("WM_S0"), atom(name), atom("ANSWER"), X.CurrentTime)
        t.settle()
        assert w.get_full_property(atom("ANSWER"), kind).value[0], name
    w.change_property(atom("PAIRS"), atom("ATOM_PAIR"), 32, [atom("VERSION"), atom("A"), atom("NONSENSE"), atom("B")])
    w.convert_selection(atom("WM_S0"), atom("MULTIPLE"), atom("PAIRS"), X.CurrentTime)
    t.settle()
    eq(list(w.get_full_property(atom("PAIRS"), atom("ATOM_PAIR")).value), [atom("VERSION"), atom("A"), atom("NONSENSE"), 0])
    eq(list(w.get_full_property(atom("A"), Xatom.INTEGER).value), [2, 0])


@test()
def blocked_parent_takes_focus(t):
    """モーダルに遮られたウィンドウが自分でフォーカスを取っても、モーダルなウィンドウに戻る"""
    a = t.window(200, 100, "a", pos=(50, 50))
    m = t.root.create_window(400, 300, 100, 60, 0, X.CopyFromParent)
    m.set_wm_transient_for(a)
    m.change_property(t.d.intern_atom("_NET_WM_STATE"), Xatom.ATOM, 32, [t.d.intern_atom("_NET_WM_STATE_MODAL")])
    m.map()
    t.settle()
    eq(t.focus(), m.id)
    a.set_input_focus(X.RevertToParent, X.CurrentTime)
    t.settle()
    eq(t.focus(), m.id)


@test()
def limits_on_adoption(t):
    """起動する前から開いていたウィンドウにも、最小の大きさを当てはめる"""
    t.wm.terminate()
    t.wm.wait()
    win = t.root.create_window(100, 100, 200, 100, 0, X.CopyFromParent)
    win.set_wm_normal_hints(flags=Xutil.PMinSize, min_width=300, min_height=50)
    win.map()
    t.d.sync()
    t.start_wm()
    t.settle()
    g = win.get_geometry()
    eq((g.width, g.height), (300, 100))


@test()
def grows_while_resizing(t):
    """サイズ変更の間にアプリが大きさを変えても、ポインタを動かした分だけ変わる"""
    win = t.window(200, 100, "w", pos=(50, 50))
    x, y, w, h = t.frame(win)
    t.move(x + w - 10, y + h - 10)
    t.press()
    t.move(x + w + 30, y + h - 10)
    win.set_wm_normal_hints(flags=Xutil.PMinSize, min_width=300, min_height=50)
    t.settle()
    t.release()
    eq(win.get_geometry().width, 300)


@test()
def click_in_app_between(t):
    """サイズ変更ボタンのクリックの間に、アプリの中を押したら、ダブルクリックにしない"""
    win = t.window(200, 100, "w", pos=(100, 100))
    at = t.frame(win)
    for x, y in ((292, 231), (200, 160), (292, 231)):
        t.click(x, y)
    eq(t.frame(win), at)


@test()
def frame_change_then_exit(t):
    """起動する前から開いていたウィンドウの枠がなくなっても、終了すると元の位置に戻る"""
    t.wm.terminate()
    t.wm.wait()
    win = t.root.create_window(100, 100, 200, 100, 0, X.CopyFromParent)
    win.map()
    t.d.sync()
    t.start_wm()
    t.settle()
    for _ in range(2):                                  # 最大化して戻しても同じ
        x, y, w, h = t.frame(win)
        t.move(x + w - 10, y + h - 10)
        t.double()
        time.sleep(0.5)
    win.change_property(t.d.intern_atom("_MOTIF_WM_HINTS"), t.d.intern_atom("_MOTIF_WM_HINTS"), 32, [2, 0, 0, 0, 0])
    t.settle()
    t.wm.terminate()
    t.wm.wait()
    g = win.get_geometry()
    eq((g.x, g.y), (100, 100))


@test()
def cycle_broken_by_close(t):
    """親子の循環が、ウィンドウが閉じてなくなったら、子を親の前に出す"""
    a, b, c = (t.window(200, 100, n, pos=(50 + 60 * i, 50)) for i, n in enumerate("abc"))
    a.set_wm_transient_for(b)
    b.set_wm_transient_for(c)
    c.set_wm_transient_for(a)
    t.settle()
    t.click(*[v + 10 for v in t.frame(a)[:2]])
    eq(t.stack(a, c), [c, a])
    b.destroy()
    t.settle()
    eq(t.stack(a, c), [a, c])


def toplevel(t, x=300, y=50, w=100, h=60, take=None, modal=False, parent=None, **kw):
    """t.window より細かく指定して開く。take が None でなければ、自分からは入力を受け取らない"""
    win = t.root.create_window(x, y, w, h, 0, X.CopyFromParent, **kw)
    if take is not None:
        win.set_wm_hints(flags=Xutil.InputHint, input=0)
        if take:
            win.set_wm_protocols([t.d.intern_atom("WM_TAKE_FOCUS")])
    if modal:
        win.change_property(t.d.intern_atom("_NET_WM_STATE"), Xatom.ATOM, 32, [t.d.intern_atom("_NET_WM_STATE_MODAL")])
    if parent:
        win.set_wm_transient_for(parent)
    win.map()
    t.settle()
    return win


def restart_around(t, prepare):
    """WM を止めて prepare を実行し、起動し直す"""
    t.wm.terminate()
    t.wm.wait()
    got = prepare()
    t.d.sync()
    t.start_wm()
    t.settle()
    return got


@test()
def click_right_after_drag(t):
    """ドラッグを終えた直後のクリックも、アプリに 1 回ずつ届く"""
    b = t.window(200, 100, "b", pos=(450, 100))
    t.window(200, 100, "a", pos=(50, 100))
    while t.d.pending_events():
        t.d.next_event()
    steps = [(X.MotionNotify, 150, 110), (X.ButtonPress,), (X.MotionNotify, 170, 150), (X.ButtonRelease,),
             (X.MotionNotify, 550, 170), (X.ButtonPress,), (X.ButtonRelease,)]
    os.kill(t.wm.pid, signal.SIGSTOP)                   # WM が処理するより先に、すべての操作を済ませる
    for s in steps:
        if len(s) == 3:
            xtest.fake_input(t.d, s[0], x=s[1], y=s[2])
        else:
            xtest.fake_input(t.d, s[0], 1)
        t.d.sync()
        time.sleep(0.005)                               # 同じ時刻のイベントにしない
    os.kill(t.wm.pid, signal.SIGCONT)
    t.settle()
    eq(t.focus(), b.id)
    eq(sum(e.type == X.ButtonPress for e in (t.d.next_event() for _ in range(t.d.pending_events()))), 1)


@test()
def drag_there_and_back(t):
    """まとめて届いた移動の途中で離れていれば、元の位置で離してもクリックとみなさない"""
    win = t.window(200, 100, "w", pos=(100, 100))
    x, y, w, h = t.frame(win)
    at = (x + w - 5, y + h - 5)
    for _ in range(2):
        os.kill(t.wm.pid, signal.SIGSTOP)
        t.move(*at)
        t.press()
        for to in ((at[0] + 30, at[1] + 30), at):
            xtest.fake_input(t.d, X.MotionNotify, x=to[0], y=to[1])
            t.d.sync()
        t.release()
        t.d.sync()
        os.kill(t.wm.pid, signal.SIGCONT)
        t.settle(0.2)
    eq(t.frame(win), (x, y, w, h))                      # ダブルクリックなら最大化する


@test(2)
def fullscreen_near_border(t):
    """枠を外すと中心が隣のモニターに移る位置でも、いまのモニターに全画面表示する"""
    for name, y, out in (("T", 0, "screen"), ("B", 512, "none")):
        subprocess.run(["xrandr", "--setmonitor", name, f"1536/400x512/133+0+{y}", out], env=t.env(), check=True)
    t.settle(0.5)
    win = t.window(400, 200, "w", pos=(200, 300))
    x, y, w, h = t.frame(win)
    t.drag(x + 100, y + 10, x + 100, 512 + 10 - h // 2 + 10)
    x, y, w, h = t.frame(win)
    assert 512 < y + h // 2 < 512 + 20, (y, h)
    change_state(t, win, 1, "FULLSCREEN")
    eq(t.frame(win), (0, 512, 1536, 512))


@test()
def focus_back_after_deaf_closes(t):
    """入力を受け取らないウィンドウの表示中に別のアプリがフォーカスを取っても、閉じると最前面のアプリに戻る"""
    c = t.window(200, 100, "c", pos=(450, 300))
    a = t.window(200, 100, "a", pos=(50, 200))
    b = toplevel(t, take=False)
    eq(t.focus(), a.id)
    c.set_input_focus(X.RevertToParent, X.CurrentTime)
    t.settle()
    b.destroy()
    t.settle()
    eq(t.focus(), a.id)


@test()
def deaf_modal_mutes(t):
    """入力を受け取らないモーダルの表示中は、関係のないアプリがフォーカスを取っても取り返す"""
    a = t.window(200, 100, "a", pos=(50, 200))
    c = t.window(200, 100, "c", pos=(450, 300))
    m = toplevel(t, take=False, modal=True, parent=a)
    c.set_input_focus(X.RevertToParent, X.CurrentTime)
    t.settle()
    assert t.focus() not in (a.id, c.id), t.focus()
    m.destroy()
    t.settle()
    eq(t.focus(), c.id)


def popup(t, x=650, y=20):
    p = t.root.create_window(x, y, 50, 50, 0, X.CopyFromParent, override_redirect=True)
    p.map()
    p.set_input_focus(X.RevertToPointerRoot, X.CurrentTime)
    t.settle()
    return p


@test()
def deaf_modal_mutes_all(t):
    """管理していないポップアップや、モーダル自身がフォーカスを取っても取り返す"""
    a = t.window(200, 100, "a", pos=(50, 200))
    m = toplevel(t, take=False, modal=True, parent=a)
    p = popup(t)
    assert t.focus() not in (a.id, m.id, p.id), t.focus()
    m.set_input_focus(X.RevertToParent, X.CurrentTime)
    t.settle()
    assert t.focus() not in (a.id, m.id, p.id), t.focus()
    m.destroy()
    t.settle()
    eq(t.focus(), a.id)


@test()
def deaf_window_keeps_popup_focus(t):
    """画面上のキーボードを開いても、管理していないポップアップからフォーカスを奪わない"""
    t.window(200, 100, "a", pos=(50, 200))
    p = popup(t)
    toplevel(t, take=False)
    eq(t.focus(), p.id)


@test()
def focus_holder_vanishes(t):
    """ポップアップや、入力欄だけが消えても、ポインターの下のアプリに入力を渡さない"""
    b = t.window(200, 100, "b", pos=(450, 300))
    a = t.window(200, 100, "a", pos=(50, 200))
    t.move(500, 350)
    p = popup(t)
    p.destroy()
    t.settle()
    eq(t.focus(), a.id)
    field = a.create_window(10, 10, 50, 20, 0, X.CopyFromParent)
    field.map()
    field.set_input_focus(X.RevertToPointerRoot, X.CurrentTime)
    t.settle()
    toplevel(t, take=False)
    eq(t.focus(), field.id)
    field.destroy()
    t.settle()
    eq(t.focus(), a.id)
    assert b.id != t.focus()


@test()
def adopts_deaf_modal(t):
    """起動する前から、入力を受け取らないモーダルの中の入力欄がフォーカスを持っていても、入力を届けない"""
    def prepare():
        m = t.root.create_window(100, 100, 200, 100, 0, X.CopyFromParent)
        m.set_wm_hints(flags=Xutil.InputHint, input=0)
        m.change_property(t.d.intern_atom("_NET_WM_STATE"), Xatom.ATOM, 32, [t.d.intern_atom("_NET_WM_STATE_MODAL")])
        field = m.create_window(10, 10, 50, 20, 0, X.CopyFromParent)
        field.map()
        m.map()
        t.d.sync()
        field.set_input_focus(X.RevertToParent, X.CurrentTime)
        return m, field
    m, field = restart_around(t, prepare)
    assert t.focus() not in (m.id, field.id), t.focus()


@test()
def embedded_before_managed(t):
    """開く要求を WM が処理する前に別の親へ移したウィンドウや、隠してすぐ移したウィンドウを、奪い返さない"""
    home = t.root.create_window(400, 100, 300, 200, 0, X.CopyFromParent, override_redirect=1)
    home.map()
    b = t.window(100, 60, "b", pos=(50, 200))
    a = t.root.create_window(100, 100, 100, 60, 0, X.CopyFromParent)
    t.settle()
    os.kill(t.wm.pid, signal.SIGSTOP)
    a.map()
    a.reparent(home, 0, 0)
    b.unmap()
    t.root.send_event(event.UnmapNotify(event=t.root, window=b, from_configure=0),
                      event_mask=X.SubstructureRedirectMask | X.SubstructureNotifyMask)
    b.reparent(home, 0, 100)
    b.map()
    t.d.sync()
    os.kill(t.wm.pid, signal.SIGCONT)
    t.settle()
    for w in (a, b):
        eq(w.query_tree().parent.id, home.id)
        eq(w.get_attributes().map_state, X.IsViewable)


@test()
def maximized_shrinks_off_screen(t):
    """最大化して左へ動かしたウィンドウが小さくなっても、画面の外に出ない"""
    win = t.window(300, 100, "w", pos=(100, 100))
    x, y, w, h = t.frame(win)
    t.move(x + w - 10, y + h - 10)
    t.double()
    t.drag(600, 10, 100, 10)
    win.set_wm_normal_hints(flags=Xutil.PMaxSize, max_width=200, max_height=2000)
    t.settle()
    x, y, w, h = t.frame(win)
    assert x + w >= 16, (x, w)


@test()
def maximized_resize_to_same(t):
    """最大化したまま大きさの変わらないサイズ変更をしても、元の大きさに戻せる"""
    win = t.window(200, 100, "w", pos=(100, 100))
    before = t.frame(win)
    t.move(before[0] + before[2] - 10, before[1] + before[3] - 10)
    t.double()
    x, y, w, h = t.frame(win)
    t.move(x + w - 10, y + h - 10)
    t.press()
    t.move(x + w - 40, y + h - 40)
    t.move(x + w - 10, y + h - 10)
    t.release()
    time.sleep(0.6)
    t.double()
    eq(t.frame(win), before)


@test()
def splash_becomes_normal(t):
    a = t.window(200, 100, "a", pos=(100, 100))
    kind = t.d.intern_atom("_NET_WM_WINDOW_TYPE")
    s = t.root.create_window(200, 150, 100, 100, 0, X.CopyFromParent)
    s.change_property(kind, Xatom.ATOM, 32, [t.d.intern_atom("_NET_WM_WINDOW_TYPE_SPLASH")])
    s.map()
    t.settle()
    s.change_property(kind, Xatom.ATOM, 32, [t.d.intern_atom("_NET_WM_WINDOW_TYPE_NORMAL")])
    t.settle()
    eq(t.stack(a, s), [a, s])
    t.click(120, 140)
    eq(t.stack(a, s), [s, a])


@test()
def deep_cycle_broken(t):
    w = [t.window(100, 60, str(i), pos=(40 + 60 * i, 60 + 40 * i)) for i in range(6)]
    for i in range(6):
        w[i].set_wm_transient_for(w[(i - 1) % 6])
    t.settle()
    for i in (4, 1, 3, 2, 0):
        w[i].configure(stack_mode=X.Above)
        t.settle()
    w[5].destroy()
    t.settle()
    order = [x.id for x in t.stack(*w[:5])]
    eq(order, [x.id for x in w[:5]])


@test()
def adopts_focus(t):
    """起動する前にフォーカスを持っていた入力欄と、重なり順を保つ"""
    def prepare():
        a = t.root.create_window(100, 100, 200, 100, 0, X.CopyFromParent)
        field = a.create_window(10, 10, 50, 20, 0, X.CopyFromParent)
        field.map()
        a.map()
        b = t.root.create_window(250, 150, 200, 100, 0, X.CopyFromParent)
        b.map()
        t.d.sync()
        field.set_input_focus(X.RevertToParent, X.CurrentTime)
        return a, b, field
    a, b, field = restart_around(t, prepare)
    eq(t.focus(), field.id)
    eq(t.stack(a, b), [a, b])
    t.wm.terminate()
    t.wm.wait()
    eq(t.focus(), field.id)


@test()
def adopts_under_popup(t):
    def prepare():
        a = t.root.create_window(100, 100, 200, 100, 0, X.CopyFromParent)
        a.map()
        p = t.root.create_window(150, 120, 50, 50, 0, X.CopyFromParent, override_redirect=1)
        p.map()
        return a, p
    a, p = restart_around(t, prepare)
    kids = [k.id for k in t.root.query_tree().children]
    assert kids.index(p.id) > kids.index(a.query_tree().parent.id)


@test()
def embedded_while_exiting(t):
    """終了する直前に別の親へ移したウィンドウを、奪い返さない"""
    a = t.window(200, 100, "a", pos=(100, 100))
    home = t.root.create_window(400, 100, 300, 200, 0, X.CopyFromParent, override_redirect=1)
    home.map()
    t.settle()
    os.kill(t.wm.pid, signal.SIGSTOP)
    a.configure(x=30, y=40, width=150, height=90)       # 移す前の要求を、移した先で当てはめない
    a.reparent(home, 5, 6)
    t.d.sync()
    t.wm.terminate()
    os.kill(t.wm.pid, signal.SIGCONT)
    t.wm.wait()
    eq(a.query_tree().parent.id, home.id)
    g = a.get_geometry()
    eq((g.x, g.y, g.width, g.height), (5, 6, 200, 100))


@test()
def restores_odd_size(t):
    """起動する前からの、刻みに合わない大きさにも戻る"""
    def prepare():
        a = t.root.create_window(100, 100, 203, 107, 0, X.CopyFromParent)
        a.set_wm_normal_hints(flags=Xutil.PResizeInc, width_inc=10, height_inc=10)
        a.map()
        return a
    a = restart_around(t, prepare)
    for _ in range(2):
        x, y, w, h = t.frame(a)
        t.move(x + w - 10, y + h - 10)
        t.double()
        time.sleep(0.5)
    g = a.get_geometry()
    eq((g.width, g.height), (203, 107))


@test()
def app_moves_while_resizing(t):
    win = t.window(200, 100, "w", pos=(100, 100))
    x, y, w, h = t.frame(win)
    t.move(x + w - 10, y + h - 10)
    t.press()
    t.move(x + w + 10, y + h + 10)
    win.configure(x=150, y=130)
    t.settle()
    t.release()
    eq(t.frame(win), (150, 130, w + 20, h + 20))


@test()
def odd_hints(t):
    """負の値や大きすぎる値があっても動き続ける"""
    win = t.window(200, 100, "w", pos=(100, 100))
    low, high = -2 ** 31, 2 ** 31 - 1
    for v in (low, high, -1, 0):
        win.set_wm_normal_hints(flags=Xutil.PMinSize | Xutil.PMaxSize | Xutil.PBaseSize | Xutil.PResizeInc | Xutil.PAspect,
                                min_width=v, min_height=v, max_width=v, max_height=v, base_width=v, base_height=v,
                                width_inc=v, height_inc=v, min_aspect={"num": v, "denum": v}, max_aspect={"num": v, "denum": v})
        win.configure(width=150, height=90)
        t.settle()
    win.set_wm_normal_hints(flags=Xutil.PAspect | Xutil.PResizeInc | Xutil.PBaseSize, width_inc=100, height_inc=100,
                            base_width=100, base_height=100, min_aspect={"num": 1, "denum": 1}, max_aspect={"num": 1, "denum": 1})
    win.configure(width=100, height=300)
    t.settle()
    g = win.get_geometry()
    eq((g.width, g.height), (100, 100))
    win.change_property(Xatom.WM_NAME, Xatom.STRING, 8, b"x" * 200000)
    win.change_property(t.d.intern_atom("_NET_WM_NAME"), t.d.intern_atom("UTF8_STRING"), 8, b"\xc1\x81\xed\xa0\x80\xf8")
    t.settle()


@test()
def moved_maximized_stays(t):
    """最大化して動かしたウィンドウは、モニターの構成が変わっても動かさない"""
    win = t.window(200, 100, "w", pos=(100, 100))
    x, y, w, h = t.frame(win)
    t.move(x + w - 10, y + h - 10)
    t.double()
    t.drag(300, 10, 330, 50)
    at = t.frame(win)
    t.run("xrandr", "--setmonitor", "M", "768/200x512/133+0+0", "none").wait()
    t.settle(0.5)
    eq(t.frame(win), at)


@test()
def moved_maximized_after_fullscreen(t):
    """最大化して動かしたウィンドウは、全画面表示の間にモニターが小さくなっていれば、解除したときに縮める"""
    win = t.window(200, 100, "w", pos=(100, 100))
    x, y, w, h = t.frame(win)
    t.move(x + w - 10, y + h - 10)
    t.double()
    t.drag(300, 10, 330, 50)
    change_state(t, win, 1, "FULLSCREEN")
    t.run("xrandr", "--setmonitor", "M", "500/150x350/100+0+0", "screen").wait()
    t.settle(0.5)
    change_state(t, win, 0, "FULLSCREEN")
    x, y, w, h = t.frame(win)
    assert w <= 500 and h <= 350, (w, h)
    assert set(MAX) <= {a.replace("_NET_WM_STATE_", "") for a in map(t.d.get_atom_name, win.get_full_property(
        t.d.intern_atom("_NET_WM_STATE"), Xatom.ATOM).value)}


@test()
def maximized_unframed_refits(t):
    """広げたまま枠をなくしても戻しても、動かしていなければ、モニターの構成が変わったときに広げ直す"""
    win = t.window(200, 100, "w", pos=(100, 100))
    x, y, w, h = t.frame(win)
    t.move(x + w - 10, y + h - 10)
    t.double()
    t.settle()
    win.change_property(t.d.intern_atom("_MOTIF_WM_HINTS"), t.d.intern_atom("_MOTIF_WM_HINTS"), 32, [2, 0, 0, 0, 0])
    t.settle()
    eq(t.frame(win), (0, 0, 768, 512))
    t.run("xrandr", "--setmonitor", "M", "600/150x400/100+0+0", "screen").wait()
    t.settle(0.5)
    eq(t.frame(win), (0, 0, 600, 400))
    win.change_property(t.d.intern_atom("_MOTIF_WM_HINTS"), t.d.intern_atom("_MOTIF_WM_HINTS"), 32, [2, 0, 1, 0, 0])
    t.settle()
    eq(t.frame(win), (0, 0, 600, 400))
    t.run("xrandr", "--delmonitor", "M").wait()
    t.run("xrandr", "--setmonitor", "N", "500/150x350/100+0+0", "screen").wait()
    t.settle(0.5)
    eq(t.frame(win), (0, 0, 500, 350))


@test()
def opened_while_closing(t):
    """クローズボタンを押している間に別のウィンドウが開いたら、離しても閉じない"""
    a = t.window(200, 100, "a", pos=(100, 100))
    x, y, w, h = t.frame(a)
    t.move(x + w - 10, y + 11)
    t.press()
    t.window(100, 100, "b", pos=(450, 300))
    t.release()
    t.settle()
    eq(t.frame(a), (x, y, w, h))


@test()
def aspect_within_rounding(t):
    win = t.window(100, 199, "w", pos=(50, 50))
    win.set_wm_normal_hints(flags=Xutil.PAspect | Xutil.PResizeInc | Xutil.PBaseSize, width_inc=100, height_inc=199,
                            base_width=0, base_height=0, min_aspect={"num": 1, "denum": 2}, max_aspect={"num": 1, "denum": 2})
    win.configure(width=101, height=199)
    t.settle()
    g = win.get_geometry()
    eq((g.width, g.height), (100, 199))
    win.set_wm_normal_hints(flags=Xutil.PAspect | Xutil.PResizeInc | Xutil.PBaseSize, width_inc=8, height_inc=13,
                            base_width=0, base_height=0, min_aspect={"num": 1, "denum": 10}, max_aspect={"num": 1, "denum": 10})
    win.configure(width=100, height=1000)
    t.settle()
    g = win.get_geometry()
    eq((g.width, g.height), (96, 962))


@test()
def increments_beat_frame_minimum(t):
    win = t.window(60, 50, "w", pos=(100, 100))
    win.set_wm_normal_hints(flags=Xutil.PResizeInc | Xutil.PMaxSize | Xutil.PBaseSize, width_inc=10, height_inc=1,
                            max_width=65, max_height=300, base_width=0, base_height=0)
    t.settle()
    x, y, w, h = t.frame(win)
    t.drag(x + w - 10, y + h - 10, x + w - 10, y + h + 30)
    eq(win.get_geometry().width, 60)


@test()
def same_size_request(t):
    win = t.window(203, 100, "w")
    win.set_wm_normal_hints(flags=Xutil.PResizeInc, width_inc=10, height_inc=10)
    win.configure(width=203, height=100)
    t.settle()
    eq(win.get_geometry().width, 203)


@test()
def click_elsewhere_between(t):
    """サイズ変更ボタンのクリックの間に、ほかのウィンドウを押したら、ダブルクリックにしない"""
    t.window(200, 100, "b", pos=(400, 100))
    a = t.window(200, 100, "a", pos=(100, 100))
    for x, y in ((292, 231), (500, 160), (292, 231)):
        xtest.fake_input(t.d, X.MotionNotify, x=x, y=y)
        xtest.fake_input(t.d, X.ButtonPress, 1)
        xtest.fake_input(t.d, X.ButtonRelease, 1)
        t.d.sync()
    t.settle()
    eq(t.frame(a), (100, 100, 202, 141))


@test()
def top_window_goes_back(t):
    """画面の上端にあったウィンドウは、タイトルバーの分だけ下げて管理し、終了するときに戻す"""
    t.wm.send_signal(signal.SIGTERM)
    t.wm.wait(10)
    win = t.root.create_window(100, 0, 200, 100, 0, X.CopyFromParent)
    win.map()
    t.settle()
    for _ in range(2):
        t.start_wm()
        eq(t.frame(win)[:2], (99, 0))
        t.wm.send_signal(signal.SIGTERM)
        eq(t.wm.wait(10), 0)
        g = win.get_geometry()
        eq((g.x, g.y), (100, 0))


@test()
def keep_inner_focus(t):
    """入力を受け取らないウィンドウをクリックしても、アプリの中の入力欄からフォーカスを奪わない"""
    a = t.window(200, 100, "a", pos=(50, 50))
    entry = a.create_window(10, 10, 50, 20, 0, X.CopyFromParent)
    entry.map()
    t.d.sync()
    entry.set_input_focus(X.RevertToParent, X.CurrentTime)
    kb = t.root.create_window(400, 50, 200, 100, 0, X.CopyFromParent)
    kb.set_wm_hints(flags=Xutil.InputHint, input=0)
    kb.set_wm_normal_hints(flags=Xutil.USPosition)
    kb.map()
    t.settle()
    t.click(450, 120)
    eq(t.focus(), entry.id)


@test()
def aspect_with_increments(t):
    win = t.root.create_window(0, 0, 105, 105, 0, X.CopyFromParent)
    win.set_wm_normal_hints(flags=Xutil.PAspect | Xutil.PResizeInc | Xutil.PBaseSize, width_inc=10, height_inc=8,
                            base_width=0, base_height=0, min_aspect={"num": 1, "denum": 1},
                            max_aspect={"num": 1, "denum": 1})
    win.map()
    t.settle()
    g = win.get_geometry()
    eq((g.width, g.height), (80, 80))


@test()
def modal_and_wheel(t):
    """モーダルなウィンドウに遮られたウィンドウには、ホイールも届かない"""
    a = t.window(200, 100, "a", pos=(50, 50))
    m = t.root.create_window(400, 50, 100, 60, 0, X.CopyFromParent)
    m.set_wm_transient_for(a)
    m.set_wm_normal_hints(flags=Xutil.USPosition)
    m.change_property(t.d.intern_atom("_NET_WM_STATE"), Xatom.ATOM, 32, [t.d.intern_atom("_NET_WM_STATE_MODAL")])
    m.map()
    t.settle()
    def wheel():
        while t.d.pending_events():
            t.d.next_event()
        t.move(100, 120)
        t.click(100, 120, 4)
        return any(e.type == X.ButtonPress for e in (t.d.next_event() for _ in range(t.d.pending_events())))
    eq(wheel(), False)
    m.destroy()
    t.settle()
    eq(wheel(), True)


@test()
def group_modal_over_family(t):
    def make(x, group=None, parent=None, modal=False):
        w = t.root.create_window(x, 100, 120, 80, 0, X.CopyFromParent)
        if group:
            w.set_wm_hints(flags=Xutil.WindowGroupHint, window_group=group)
        w.set_wm_normal_hints(flags=Xutil.USPosition)
        if parent:
            w.set_wm_transient_for(parent)
        if modal:
            w.change_property(t.d.intern_atom("_NET_WM_STATE"), Xatom.ATOM, 32, [t.d.intern_atom("_NET_WM_STATE_MODAL")])
        w.map()
        t.settle()
        return w
    a = make(50)
    b = make(200, t.root, a)
    m = make(350, t.root, modal=True)
    t.click(100, 150)
    eq(t.focus(), a.id)
    eq(t.stack(a, b, m), [a, b, m])
    lost = make(500, t.root, modal=True, parent=t.d.create_resource_object("window", t.root.id + 0x12345))
    t.click(100, 150)
    eq(t.focus(), a.id)
    m.destroy()
    t.click(210, 110)                       # 親の見つからないモーダルは、グループを遮らない
    eq(t.focus(), b.id)


@test()
def child_of_later_group_modal(t):
    """後から開いたモーダルの子は、先に開いたモーダルに遮られない"""
    def make(x, parent=None):
        w = t.root.create_window(x, 100, 120, 80, 0, X.CopyFromParent)
        w.set_wm_hints(flags=Xutil.WindowGroupHint, window_group=t.root)
        w.set_wm_normal_hints(flags=Xutil.USPosition)
        if parent:
            w.set_wm_transient_for(parent)
        w.change_property(t.d.intern_atom("_NET_WM_STATE"), Xatom.ATOM, 32, [t.d.intern_atom("_NET_WM_STATE_MODAL")])
        w.map()
        t.settle()
        return w
    x, y = make(50), make(200)
    z = make(350, y)
    eq(t.focus(), z.id)
    t.click(60, 110)
    eq(t.focus(), z.id)
    eq(t.stack(x, y, z), [x, y, z])


@test()
def aspect_grows_on_grid(t):
    win = t.root.create_window(0, 0, 101, 100, 0, X.CopyFromParent)
    win.set_wm_normal_hints(flags=Xutil.PAspect | Xutil.PResizeInc | Xutil.PBaseSize | Xutil.PMinSize, width_inc=10,
                            height_inc=10, base_width=0, base_height=0, min_width=101, min_height=100,
                            min_aspect={"num": 1, "denum": 1}, max_aspect={"num": 1, "denum": 1})
    win.map()
    t.settle()
    g = win.get_geometry()
    eq((g.width, g.height), (110, 110))


@test()
def aspect_impossible(t):
    """両立しない指定でも、長く止まらない。最大化は縦横比を無視する"""
    win = t.root.create_window(0, 0, 100, 101, 0, X.CopyFromParent)
    win.set_wm_normal_hints(flags=Xutil.PAspect | Xutil.PResizeInc | Xutil.PBaseSize | Xutil.PMaxSize, width_inc=1,
                            height_inc=2, base_width=0, base_height=1, max_width=0x7fffffff, max_height=0x7fffffff,
                            min_aspect={"num": 2000001, "denum": 2000000}, max_aspect={"num": 2000001, "denum": 2000000})
    start = time.time()
    win.map()
    t.settle()
    x, y, w, h = t.frame(win)
    assert time.time() - start < 1
    win.set_wm_normal_hints(flags=Xutil.PAspect, min_aspect={"num": 1, "denum": 1}, max_aspect={"num": 1, "denum": 1})
    t.settle()
    x, y, w, h = t.frame(win)
    t.move(x + w - 10, y + h - 10)
    t.double()
    eq(t.frame(win), (0, 0, 768, 512))


@test()
def maximize_then_move(t):
    win = t.window(200, 100, "m", pos=(100, 100))
    t.move(100 + 192, 100 + 131)
    t.double()
    eq(t.frame(win), (0, 0, 768, 512))
    win.set_wm_normal_hints(flags=Xutil.PAspect, min_aspect={"num": 1, "denum": 1}, max_aspect={"num": 1, "denum": 1})
    t.settle()
    eq(t.frame(win), (0, 0, 768, 512))
    win.set_wm_normal_hints(flags=0)
    t.settle()
    t.drag(300, 10, 290, 30)
    eq(t.frame(win), (-10, 20, 768, 512))
    t.drag(300, 30, 270, 5)
    eq(t.frame(win), (-40, 0, 768, 512))
    t.drag(300, 10, 330, 10)
    t.move(758 - 10, 502)
    t.double()
    eq(t.frame(win), (100, 100, 202, 141))


@test()
def off_screen(t):
    for pos, want in (((100, -300), (100, 0)), ((5000, 100), (752, 100)), ((-900, 600), (16 - 202, 496))):
        eq(t.frame(t.window(200, 100, "o", pos=pos))[:2], want)


@test()
def background_change_keeps_focus(t):
    """後ろのウィンドウのプロパティが変わっても、アプリの中の入力欄からフォーカスを奪わない"""
    b = t.window(200, 100, "b", pos=(400, 50))
    a = t.window(200, 100, "a", pos=(50, 50))
    entry = a.create_window(10, 10, 50, 20, 0, X.CopyFromParent)
    entry.map()
    t.d.sync()
    entry.set_input_focus(X.RevertToParent, X.CurrentTime)
    b.set_wm_hints(flags=Xutil.WindowGroupHint, window_group=b)
    b.set_wm_transient_for(t.root)
    t.settle()
    eq(t.focus(), entry.id)


@test()
def raise_over_splash(t):
    a = t.window(300, 200, "a", pos=(200, 150))
    s = t.root.create_window(0, 0, 200, 100, 0, X.CopyFromParent)
    s.change_property(t.d.intern_atom("_NET_WM_WINDOW_TYPE"), Xatom.ATOM, 32,
                      [t.d.intern_atom("_NET_WM_WINDOW_TYPE_SPLASH")])
    s.map()
    t.settle()
    eq(t.stack(a, s), [a, s])
    a.configure(stack_mode=X.Above)
    t.settle()
    eq(t.stack(a, s), [s, a])


@test()
def adopt_off_screen(t):
    """画面の外にあった既存のウィンドウは、見える位置に移して管理し、終了するときに戻す"""
    t.wm.send_signal(signal.SIGTERM)
    t.wm.wait(10)
    win = t.root.create_window(1500, 900, 200, 100, 0, X.CopyFromParent)
    win.map()
    t.settle()
    for _ in range(2):
        t.start_wm()
        eq(t.frame(win)[:2], (752, 496))
        t.wm.send_signal(signal.SIGTERM)
        eq(t.wm.wait(10), 0)
        g = win.get_geometry()
        eq((g.x, g.y), (1500, 900))


@test()
def smaller_screen(t):
    big = t.window(200, 100, "big", pos=(100, 100))
    t.move(100 + 192, 100 + 131)
    t.double()
    far = t.window(100, 50, "far", pos=(650, 420))
    for args in (["--newmode", "small", "25", "640", "656", "752", "800", "400", "401", "404", "420"],
                 ["--addmode", "screen", "small"], ["--output", "screen", "--mode", "small"]):
        subprocess.run(["xrandr", *args], env=t.env(), check=True)
    t.settle(0.5)
    eq(t.frame(far)[:2], (624, 384))
    eq(t.frame(big), (0, 0, 640, 400))


@test()
def panel_dialog(t):
    """パネルが開いたダイアログは、パネルより前に出る"""
    dock = t.root.create_window(0, 0, 300, 60, 0, X.CopyFromParent)
    dock.change_property(t.d.intern_atom("_NET_WM_WINDOW_TYPE"), Xatom.ATOM, 32,
                         [t.d.intern_atom("_NET_WM_WINDOW_TYPE_DOCK")])
    dock.map()
    t.settle()
    a = t.window(200, 100, "a")
    dlg = t.window(200, 100, "d", dialog=dock, pos=(10, 10))
    eq(t.stack(dock, a, dlg), [a, dock, dlg])
    b = t.window(200, 100, "b")
    b.destroy()
    t.settle()
    eq(t.focus(), dlg.id)                   # 一番前にあるもの


@test()
def panel_dies_first(t):
    dock = t.root.create_window(0, 0, 300, 60, 0, X.CopyFromParent)
    dock.change_property(t.d.intern_atom("_NET_WM_WINDOW_TYPE"), Xatom.ATOM, 32,
                         [t.d.intern_atom("_NET_WM_WINDOW_TYPE_DOCK")])
    dock.map()
    dlg = t.window(200, 100, "d", dialog=dock, pos=(10, 10))
    a = t.window(200, 100, "a")
    eq(t.stack(a, dlg), [a, dlg])
    dock.destroy()
    t.settle()
    eq(t.stack(a, dlg), [dlg, a])


@test()
def close_asks_twice(t):
    """WM_DELETE_WINDOW のないウィンドウは接続を切って閉じる。同じ接続にほかのウィンドウがあれば、2 回目で切る"""
    def cut(d):
        try:
            d.sync()
            return False
        except error.ConnectionClosedError:
            return True
    for server in ((), ("-maxclients", "2048")):            # 接続の中で使う ID の桁数が変わる
        u = Session(server=server)
        try:
            alone, other = display.Display(u.name), display.Display(u.name)
            u.window(200, 100, "alone", d=alone, pos=(300, 250))
            u.window(200, 100, "doc", delete=True, d=other, pos=(50, 50))
            u.window(200, 100, "palette", d=other, pos=(300, 50))
            u.click(300 + 192, 50 + 11)
            eq(cut(other), False)
            u.click(300 + 192, 50 + 11)
            eq((cut(other), cut(alone)), (True, False))
            u.click(300 + 192, 250 + 11)
            eq(cut(alone), True)
        finally:
            u.close()


@test()
def modal_while_closing(t):
    """クローズボタンを押している間にモーダルなウィンドウが開いたら、離しても閉じない"""
    a = t.window(200, 100, "a", pos=(50, 50), delete=True)
    for quiet in (False, True):
        t.move(50 + 192, 50 + 11)
        t.press()
        m = t.root.create_window(400, 300, 100, 60, 0, X.CopyFromParent)
        m.set_wm_transient_for(a)
        m.change_property(t.d.intern_atom("_NET_WM_STATE"), Xatom.ATOM, 32, [t.d.intern_atom("_NET_WM_STATE_MODAL")])
        if quiet:
            m.change_property(t.d.intern_atom("_NET_WM_USER_TIME"), Xatom.CARDINAL, 32, [0])
        m.map()
        t.settle()
        while t.d.pending_events():
            t.d.next_event()
        t.release()
        t.settle()
        assert not any(e.type == X.ClientMessage for e in (t.d.next_event() for _ in range(t.d.pending_events())))
        m.destroy()
        t.settle()


@test()
def frame_removed_while_maximized(t):
    win = t.window(200, 100, "w", pos=(100, 100))
    t.move(100 + 192, 100 + 131)
    t.double()
    full = t.frame(win)
    win.change_property(t.d.intern_atom("_MOTIF_WM_HINTS"), t.d.intern_atom("_MOTIF_WM_HINTS"), 32, [2, 0, 0, 0, 0])
    t.settle()
    eq(t.frame(win), full)                  # 広げたまま。戻すのは _NET_WM_STATE で頼める


@test()
def shaped_without_frame(t):
    """枠がなく四角でないウィンドウは、形の外に後ろが見える。途中で形が変わっても同じ"""
    win = t.window(100, 100, "s", pos=(100, 100), motif=0)
    def seen():
        t.grab()
        return {t.px(x, 110) for x in range(110, 126)}, {t.px(x, 190) for x in range(170, 186)}
    whole = seen()
    win.shape_rectangles(shape.SO.Set, shape.SK.Bounding, 0, 0, 0, [(0, 0, 50, 50)])
    t.settle()
    part = seen()
    eq(part[0], whole[0])
    assert part[1] != whole[1] and part[1] != {L}, part


@test()
def group_modal_over_panel_dialog(t):
    dock = t.root.create_window(0, 0, 300, 60, 0, X.CopyFromParent)
    dock.change_property(t.d.intern_atom("_NET_WM_WINDOW_TYPE"), Xatom.ATOM, 32,
                         [t.d.intern_atom("_NET_WM_WINDOW_TYPE_DOCK")])
    dock.map()
    def member(parent, modal):
        w = t.root.create_window(50, 100, 100, 60, 0, X.CopyFromParent)
        w.set_wm_hints(flags=Xutil.WindowGroupHint, window_group=dock)
        w.set_wm_transient_for(parent)
        if modal:
            w.change_property(t.d.intern_atom("_NET_WM_STATE"), Xatom.ATOM, 32, [t.d.intern_atom("_NET_WM_STATE_MODAL")])
        w.map()
        t.settle()
        return w
    a = member(dock, False)
    b = member(t.root, True)
    eq(t.stack(dock, a, b), [dock, a, b])
    # 前に出たモーダルの子と、それだけを遮る別のグループのモーダル
    other = t.window(100, 60, "other", pos=(500, 300))
    c = t.root.create_window(300, 100, 100, 60, 0, X.CopyFromParent)
    d = t.root.create_window(320, 120, 100, 60, 0, X.CopyFromParent)
    for w in (c, d):
        w.set_wm_hints(flags=Xutil.WindowGroupHint, window_group=other)
    c.set_wm_transient_for(b)
    d.change_property(t.d.intern_atom("_NET_WM_STATE"), Xatom.ATOM, 32, [t.d.intern_atom("_NET_WM_STATE_MODAL")])
    for w in (c, d):
        w.map()
        t.settle()
    eq(t.stack(dock, b, c, d), [dock, b, c, d])


@test()
def focus_holder_dies(t):
    """WM_TAKE_FOCUS に応えないアプリを待つ間に、フォーカスの残っていたウィンドウが消える"""
    a = t.window(200, 100, "a", pos=(50, 50))
    w = t.root.create_window(300, 50, 100, 60, 0, X.CopyFromParent)
    w.set_wm_hints(flags=Xutil.InputHint, input=0)
    w.set_wm_protocols([t.d.intern_atom("WM_TAKE_FOCUS")])
    w.map()
    t.settle()
    eq(t.focus(), a.id)
    a.destroy()
    t.settle()
    assert t.focus() not in (X.PointerRoot, X.NONE, t.root.id)


@test()
def hints_after_maximize_and_move(t):
    win = t.window(200, 100, "w", pos=(100, 100))
    t.move(100 + 192, 100 + 131)
    t.double()
    t.drag(200, 10, 230, 50)
    x, y, w, h = t.frame(win)
    eq((x, y), (30, 40))
    win.set_wm_normal_hints(flags=Xutil.PResizeInc, width_inc=7, height_inc=13)
    t.settle()
    eq(t.frame(win), (x, y, w, h))


@test()
def wheel_while_dragging(t):
    win = t.window(200, 100, "w", pos=(100, 100))
    t.move(200, 110)
    t.press()
    t.move(230, 130)
    t.click(230, 130, 4)
    t.release()
    eq(t.frame(win)[:2], (130, 120))


@test()
def take_focus_modal(t):
    """WM_TAKE_FOCUS だけのモーダルが開いたら、アプリがフォーカスを移す前でも、親には入力させない"""
    a = t.window(200, 100, "a", pos=(50, 50))
    m = t.root.create_window(300, 50, 100, 60, 0, X.CopyFromParent)
    m.set_wm_transient_for(a)
    m.set_wm_hints(flags=Xutil.InputHint, input=0)
    m.set_wm_protocols([t.d.intern_atom("WM_TAKE_FOCUS")])
    m.change_property(t.d.intern_atom("_NET_WM_STATE"), Xatom.ATOM, 32, [t.d.intern_atom("_NET_WM_STATE_MODAL")])
    m.map()
    t.settle()
    assert t.focus() != a.id


@test()
def slow_take_focus(t):
    """WM_TAKE_FOCUS に応えないアプリをはさんでも、モーダルに遮られたウィンドウには入力させない"""
    def lazy(x, parent=None):
        w = t.root.create_window(x, 50, 100, 60, 0, X.CopyFromParent)
        w.set_wm_hints(flags=Xutil.InputHint, input=0)
        w.set_wm_protocols([t.d.intern_atom("WM_TAKE_FOCUS")])
        w.set_wm_normal_hints(flags=Xutil.USPosition)
        if parent:
            w.set_wm_transient_for(parent)
            w.change_property(t.d.intern_atom("_NET_WM_STATE"), Xatom.ATOM, 32, [t.d.intern_atom("_NET_WM_STATE_MODAL")])
        w.map()
        t.settle()
        return w
    a = t.window(200, 100, "a", pos=(50, 50))
    lazy(300)
    eq(t.focus(), a.id)
    lazy(450, a)
    assert t.focus() != a.id


@test()
def shrink_off_screen(t):
    win = t.window(500, 100, "w", pos=(100, 150))
    t.drag(405, 160, 5, 160)                            # 端までは動かさない。広がってしまう
    eq(t.frame(win)[0], -300)
    win.set_wm_normal_hints(flags=Xutil.PMaxSize, max_width=200, max_height=100)
    t.settle()
    eq(t.frame(win)[:3], (16 - 202, 150, 202))


@test()
def modal_blocks_only_parent(t):
    def child(x, parent, modal):
        w = t.root.create_window(x, 300, 100, 60, 0, X.CopyFromParent)
        w.set_wm_transient_for(parent)
        w.set_wm_normal_hints(flags=Xutil.USPosition)
        if modal:
            w.change_property(t.d.intern_atom("_NET_WM_STATE"), Xatom.ATOM, 32, [t.d.intern_atom("_NET_WM_STATE_MODAL")])
        w.map()
        t.settle()
        return w
    a = t.window(200, 100, "a", pos=(50, 50))
    b = child(50, a, False)
    c = child(250, b, True)
    t.click(100, 120)
    eq(t.focus(), a.id)
    t.click(100, 340)
    eq(t.focus(), c.id)


@test()
def input_only(t):
    w = t.root.create_window(0, 0, 50, 50, 0, 0, X.InputOnly, X.CopyFromParent)
    w.map()
    t.settle()
    eq((w.query_tree().parent, w.get_attributes().map_state), (t.root, X.IsViewable))


@test()
def type_change(t):
    a = t.window(200, 100, "a")
    b = t.window(200, 100, "b")
    kind = t.d.intern_atom("_NET_WM_WINDOW_TYPE")
    b.change_property(kind, Xatom.ATOM, 32, [t.d.intern_atom("_NET_WM_WINDOW_TYPE_DESKTOP")])
    t.settle()
    eq(t.focus(), a.id)
    eq(t.stack(a, b), [b, a])
    b.change_property(kind, Xatom.ATOM, 32, [t.d.intern_atom("UNKNOWN_TYPE")])
    t.settle()
    eq(t.frame(b)[2:], (202, 141))


@test()
def many_children(t):
    a = t.window(300, 200, "a", pos=(100, 100))
    kids = []
    for i in range(40):
        k = t.root.create_window(0, 0, 20, 20, 0, X.CopyFromParent)
        k.set_wm_transient_for(a)
        k.map()
        kids.append(k)
    t.settle(0.5)
    b = t.window(200, 100, "b", pos=(450, 100))
    order = t.stack(*kids)
    t.click(110, 110)
    eq(t.focus(), a.id)
    eq(t.stack(a, b, *kids), [b, a, *order])


@test()
def configure_respects_hints(t):
    win = t.window(200, 100, "c", fixed=True)
    win.configure(width=50, height=50)
    t.settle()
    g = win.get_geometry()
    eq((g.width, g.height), (200, 100))
    win.set_wm_normal_hints(flags=Xutil.PMinSize | Xutil.PMaxSize, min_width=50, max_width=50, min_height=60,
                            max_height=60)
    t.settle()
    g = win.get_geometry()
    eq((g.width, g.height), (50, 60))


@test()
def window_type_wins(t):
    a = t.window(300, 200, "a")
    b = t.d.screen().root.create_window(0, 0, 80, 40, 0, X.CopyFromParent)
    b.change_property(t.d.intern_atom("_NET_WM_WINDOW_TYPE"), Xatom.ATOM, 32,
                      [t.d.intern_atom("_NET_WM_WINDOW_TYPE_UTILITY")])
    b.set_wm_transient_for(a)
    b.set_wm_normal_hints(flags=Xutil.PMinSize | Xutil.PMaxSize, min_width=80, max_width=80, min_height=40,
                          max_height=40)
    b.map()
    t.settle()
    eq(t.frame(b)[2:], (82, 63))


@test()
def transient_set_later(t):
    a = t.window(200, 100, "a", pos=(100, 100))
    b = t.window(200, 100, "b", pos=(150, 150))
    c = t.window(200, 100, "c", pos=(400, 100))
    a.set_wm_transient_for(b)
    t.settle()
    eq(t.stack(a, b, c), [b, a, c])
    eq(t.focus(), c.id)
    b.set_wm_transient_for(a)               # 循環したら、親がないものとして扱う
    t.settle()
    eq(t.stack(a, b, c), [b, a, c])
    t.window(100, 100, "d")


@test()
def no_input_window(t):
    c = t.window(200, 100, "c")
    a = t.window(200, 100, "a")
    b = t.d.screen().root.create_window(0, 0, 100, 100, 0, X.CopyFromParent)
    b.set_wm_hints(flags=Xutil.InputHint, input=0)
    b.map()
    t.settle()
    eq(t.stack(a, b), [a, b])
    eq(t.focus(), a.id)
    c.configure(stack_mode=X.Above)
    t.settle()
    b.configure(stack_mode=X.Above)
    t.settle()
    eq(t.focus(), c.id)                     # フォーカスは元のまま
    c.destroy()                             # フォーカスを持っていたウィンドウが消えても、ほかのアプリには移さない
    t.settle()
    assert t.focus() not in (a.id, b.id)


@test()
def focus_after_app_took_it(t):
    """アプリが自分でフォーカスを移した後でも、次のウィンドウにフォーカスが移る"""
    a = t.window(200, 100, "a")
    b = t.window(200, 100, "b")
    b.set_input_focus(X.RevertToParent, X.CurrentTime)
    t.settle(0.3)
    b.destroy()
    t.settle()
    eq(t.focus(), a.id)
    t.root.set_input_focus(X.RevertToParent, X.CurrentTime)
    x, y, w, h = t.frame(a)
    t.click(x + 20, y + 10)
    eq(t.focus(), a.id)


@test()
def stolen_window(t):
    """アプリが別の親へ移したウィンドウをクリックしても、ポインタが固まらない"""
    a = t.window(200, 100, "a", pos=(50, 100))
    b = t.window(200, 100, "b", pos=(400, 100))
    home = t.root.create_window(50, 300, 300, 200, 0, X.CopyFromParent, override_redirect=1)
    home.map()
    a.reparent(home, 0, 0)
    a.map()
    t.settle()
    for name in ("WM_STATE", "_NET_FRAME_EXTENTS"):
        eq(a.get_full_property(t.d.intern_atom(name), X.AnyPropertyType), None)
    while t.d.pending_events():
        t.d.next_event()
    t.click(100, 350)
    t.click(100, 350)
    n = sum(e.type == X.ButtonPress for e in (t.d.next_event() for _ in range(t.d.pending_events())))
    eq(n, 2)


@test()
def shaped_app(t):
    t.run("xeyes", "-geometry", "150x100+200+200")
    time.sleep(0.6)
    t.check(200, 200, [(L, 2, 23, 5, 25)])


@test()
def fixed_while_maximized(t):
    win = t.window(200, 100, "m")
    x, y, w, h = t.frame(win)
    t.move(x + w - 10, y + h - 10)
    t.double()
    eq(t.frame(win)[2], 768)
    win.set_wm_normal_hints(flags=Xutil.PMinSize | Xutil.PMaxSize, min_width=220, max_width=220, min_height=90,
                            max_height=90)
    t.settle()
    eq(t.frame(win), (x, y, 222, 113))


@test()
def synthetic_configure(t):
    win = t.d.screen().root.create_window(100, 100, 200, 100, 5, X.CopyFromParent, event_mask=X.StructureNotifyMask)
    win.map()
    t.settle()
    x, y, w, h = t.frame(win)
    while t.d.pending_events():
        t.d.next_event()
    win.configure(x=300, y=200)
    t.settle()
    ev = [e for e in (t.d.next_event() for _ in range(t.d.pending_events())) if e.type == X.ConfigureNotify][-1]
    x, y, w, h = t.frame(win)
    eq((ev.x, ev.y, ev.border_width), (x + 1 - 5, y + 22 - 5, 5))


@test()
def close_button(t):
    other = display.Display(t.name)
    keep = t.window(200, 100, "keep")
    win = t.window(200, 100, "bye", delete=True)
    x, y, w, h = t.frame(win)
    cx, cy = x + w - 10, y + 12
    t.move(cx, cy)
    t.press()
    t.grab()
    eq(t.px(x + w - 17, y + 5), D)
    t.move(cx - 60, cy + 40)
    t.release()                            # 外で離す
    while t.d.pending_events():
        t.d.next_event()
    t.click(cx, cy)
    msgs = [e for e in (t.d.next_event() for _ in range(t.d.pending_events())) if e.type == X.ClientMessage]
    eq(len(msgs), 1)
    eq(msgs[0].data[1][0], t.d.intern_atom("WM_DELETE_WINDOW"))
    win.destroy()
    t.settle()
    eq(t.focus(), keep.id)
    rude = t.window(200, 100, "rude", d=other)   # WM_DELETE_WINDOW に対応しない
    x, y, w, h = t.frame(rude)
    t.click(x + w - 10, y + 12)
    time.sleep(0.3)
    ids = [c.id for f in t.root.query_tree().children for c in f.query_tree().children]
    assert rude.id not in ids, "閉じていない"


@test()
def undecorated(t):
    win = t.window(200, 100, "csd", motif=0)
    eq(t.frame(win)[2:], (200, 100))


@test()
def withdraw_and_remap(t):
    win = t.window(200, 100, "w")
    win.unmap()
    t.settle()
    state = win.get_full_property(t.d.intern_atom("WM_STATE"), X.AnyPropertyType).value[0]
    eq((state, win.query_tree().parent), (0, t.root))
    win.map()
    t.settle()
    assert win.query_tree().parent != t.root
    eq(win.get_full_property(t.d.intern_atom("WM_STATE"), X.AnyPropertyType).value[0], 1)


@test()
def remap_keeps_place(t):
    """位置を指定したウィンドウを、隠して出し直してもずれない"""
    for g in (X.NorthWestGravity, X.SouthEastGravity, X.StaticGravity):
        win = t.window(200, 100, "w", pos=(150, 160), win_gravity=g)
        at = t.frame(win)
        for _ in range(2):
            win.unmap()
            t.settle()
            win.map()
            t.settle()
            eq(t.frame(win), at)
        win.destroy()


@test()
def fake_reparent(t):
    """合成の ReparentNotify があっても、隠しただけのウィンドウを壊さない"""
    win = t.window(200, 100, "w")
    t.d.grab_server()
    win.unmap()
    frame = win.query_tree().parent
    win.send_event(event.ReparentNotify(event=win, window=win, parent=t.root, x=0, y=0, override=0),
                   event_mask=X.StructureNotifyMask)
    t.d.ungrab_server()
    t.settle()
    win.map()
    t.settle()
    assert win.query_tree().parent != t.root
    eq(win.get_attributes().map_state, X.IsViewable)


@test()
def app_grabs_a_button(t):
    """アプリが一部のボタンをグラブしていても、クリックで前に出て、モーダルなウィンドウは操作を遮る"""
    a = t.window(200, 100, "a", pos=(50, 50))
    a.grab_button(1, X.ControlMask, False, X.ButtonPressMask, X.GrabModeAsync, X.GrabModeAsync, 0, 0)
    a.change_attributes(event_mask=X.ButtonPressMask)
    b = t.window(200, 100, "b", pos=(300, 250))
    t.click(150, 120)
    eq(t.focus(), a.id)
    m = t.root.create_window(300, 50, 100, 60, 0, X.CopyFromParent)
    m.set_wm_transient_for(a)
    m.change_property(t.d.intern_atom("_NET_WM_STATE"), Xatom.ATOM, 32, [t.d.intern_atom("_NET_WM_STATE_MODAL")])
    m.map()
    t.settle()
    while t.d.pending_events():
        t.d.next_event()
    t.click(150, 120)
    assert not any(e.type == X.ButtonPress for e in (t.d.next_event() for _ in range(t.d.pending_events())))
    eq(t.focus(), m.id)


@test()
def quick_click_on_title(t):
    """アクティブでない枠を、待たずに押して離しても、ドラッグが残らない"""
    a = t.window(200, 100, "a", pos=(50, 50))
    b = t.window(200, 100, "b", pos=(300, 250))
    for win, x, y in ((a, 100, 60), (b, 350, 260)) * 5:
        t.move(x, y)
        xtest.fake_input(t.d, X.ButtonPress, 1)
        xtest.fake_input(t.d, X.ButtonRelease, 1)
        t.settle()
        eq(t.focus(), win.id)
        t.move(x + 40, y + 40)
        t.settle()
        eq(t.root.grab_pointer(False, 0, X.GrabModeAsync, X.GrabModeAsync, 0, 0, X.CurrentTime), X.GrabSuccess)
        t.d.ungrab_pointer(X.CurrentTime)
        t.d.sync()
    eq((t.frame(a)[:2], t.frame(b)[:2]), ((50, 50), (300, 250)))


@test()
def map_while_quitting(t):
    win = t.root.create_window(50, 50, 100, 60, 0, X.CopyFromParent)
    t.d.sync()
    t.wm.send_signal(signal.SIGTERM)
    t.wm.send_signal(signal.SIGSTOP)
    win.map()
    t.d.flush()  # 止まった WM がサーバーをグラブしていると、sync は戻らない
    t.wm.send_signal(signal.SIGCONT)
    eq(t.wm.wait(10), 0)
    t.d.sync()
    eq(win.get_attributes().map_state, X.IsViewable)
    t.start_wm()


@test()
def adopt_then_maximize(t):
    """起動したときに動かした分は、途中で最大化して戻しても、終了するときに戻す"""
    t.wm.send_signal(signal.SIGTERM)
    t.wm.wait(10)
    win = t.root.create_window(100, 0, 200, 100, 0, X.CopyFromParent)
    win.map()
    t.settle()
    t.start_wm()
    x, y, w, h = t.frame(win)
    t.move(x + w - 10, y + h - 10)
    t.double()
    eq(t.frame(win)[:2], (0, 0))
    _, _, fw, fh = t.frame(win)
    time.sleep(0.6)
    t.move(fw - 10, fh - 10)
    t.double()
    eq(t.frame(win), (x, y, w, h))
    t.wm.send_signal(signal.SIGTERM)
    eq(t.wm.wait(10), 0)
    g = win.get_geometry()
    eq((g.x, g.y), (100, 0))
    t.start_wm()


@test()
def group_change_keeps_focus(t):
    a = t.window(200, 100, "a", pos=(50, 50))
    field = a.create_window(0, 0, 50, 20, 0, X.CopyFromParent)
    field.map()
    field.set_input_focus(X.RevertToParent, X.CurrentTime)
    t.settle()
    a.set_wm_hints(flags=Xutil.WindowGroupHint, window_group=a)
    t.settle()
    eq(t.focus(), field.id)


@test()
def popup_keeps_focus(t):
    """管理していないポップアップがフォーカスを持っているとき、ほかのウィンドウが閉じても奪わない"""
    a = t.window(200, 100, "a", pos=(50, 50))
    b = t.window(200, 100, "b", pos=(300, 250))
    p = t.root.create_window(400, 50, 50, 50, 0, X.CopyFromParent, override_redirect=True)
    p.map()
    p.set_input_focus(X.RevertToPointerRoot, X.CurrentTime)
    t.settle()
    a.destroy()
    t.settle()
    eq(t.focus(), p.id)


@test()
def panel_dialog_stays_on_quit(t):
    def dock(x):
        w = t.root.create_window(x, 0, 300, 60, 0, X.CopyFromParent)
        w.change_property(t.d.intern_atom("_NET_WM_WINDOW_TYPE"), Xatom.ATOM, 32,
                          [t.d.intern_atom("_NET_WM_WINDOW_TYPE_DOCK")])
        w.map()
        t.settle()
        return w
    p = dock(0)
    dlg = t.window(200, 100, "d", dialog=p, pos=(10, 10))
    q = dock(100)
    dlg.configure(stack_mode=X.Above)
    t.settle()
    before = t.stack(p, dlg, q)
    t.wm.send_signal(signal.SIGTERM)
    eq(t.wm.wait(10), 0)
    ids = {w.id: w for w in (p, dlg, q)}
    eq([ids[w.id] for w in t.root.query_tree().children if w.id in ids], before)
    t.start_wm()


@test()
def focus_model_changes(t):
    a = t.window(200, 100, "a", pos=(50, 50))
    b = t.root.create_window(300, 50, 100, 60, 0, X.CopyFromParent)
    b.set_wm_hints(flags=Xutil.InputHint, input=0)
    b.set_wm_protocols([t.d.intern_atom("WM_TAKE_FOCUS")])
    b.map()
    t.settle()
    eq(t.focus(), a.id)
    b.set_wm_hints(flags=Xutil.InputHint, input=1)
    t.settle()
    eq(t.focus(), b.id)


@test()
def drag_on_second_monitor(t):
    for name, x, out in (("L", 0, "screen"), ("R", 384, "none")):
        subprocess.run(["xrandr", "--setmonitor", name, f"384/100x512/130+{x}+0", out], env=t.env(), check=True,
                       stdout=subprocess.DEVNULL)
    t.settle()
    win = t.window(200, 100, "w", pos=(450, 100))
    t.drag(500, 110, 760, 310)                          # 半分以上が画面の外に出る
    eq(t.frame(win)[:2], (710, 300))
    win.configure(x=2000, y=300)
    t.settle()
    eq(t.frame(win)[:2], (768 - 16, 300))


@test()
def lower_behind(t):
    """後ろのウィンドウが自分で下がっても、アクティブなウィンドウは変わらない"""
    c = t.window(200, 100, "c", pos=(300, 250))
    a = t.window(200, 100, "a", pos=(50, 50))
    t.window(100, 50, "b", dialog=a, pos=(60, 200))
    t.click(150, 60)
    eq(t.focus(), a.id)
    c.configure(stack_mode=X.Below)
    t.settle()
    eq(t.focus(), a.id)


@test()
def increments_below_base(t):
    win = t.window(200, 100, "w")
    win.set_wm_normal_hints(flags=Xutil.PMinSize | Xutil.PBaseSize | Xutil.PResizeInc, min_width=100, min_height=50,
                            base_width=120, base_height=50, width_inc=10, height_inc=1)
    win.configure(width=115)
    t.settle()
    eq(win.get_geometry().width, 110)


@test()
def configure_request(t):
    win = t.window(200, 100, "c", pos=(100, 100))
    eq(t.frame(win)[:2], (100, 100))
    win.configure(x=150, y=160, width=250, height=120)
    t.settle()
    eq(t.frame(win), (150, 160, 252, 120 + 41))
    win.configure(width=260)                # 大きさだけ変えても位置は動かない
    t.settle()
    eq(t.frame(win)[:2], (150, 160))
    s = t.window(100, 100, "static", pos=(300, 200), win_gravity=X.StaticGravity)
    eq(t.frame(s)[:2], (299, 178))
    se = t.window(100, 100, "se", pos=(500, 300), win_gravity=X.SouthEastGravity)
    eq(t.frame(se)[:2], (498, 259))


@test()
def hints_change(t):
    win = t.window(200, 100, "h")
    win.set_wm_normal_hints(flags=Xutil.PMinSize | Xutil.PMaxSize, min_width=200, max_width=200, min_height=100,
                            max_height=100)
    t.settle()
    eq(t.frame(win)[3], 22 + 100 + 1)


@test()
def title_change(t):
    win = t.window(300, 50, "")
    x, y, w, h = t.frame(win)
    t.check(x, y, [(W, 60, 6, 236, 19)])
    small = t.window(80, 50, "")
    sx, sy, _, _ = t.frame(small)
    t.check(sx, sy, [(K, 28, 4, 47, 4)])
    small.destroy()
    t.settle()
    win.change_property(t.d.intern_atom("_NET_WM_NAME"), t.d.intern_atom("UTF8_STRING"), 8,
                        "変更 \U0001f600 \u0301é".encode() + b"\xff\xe3\x81")
    t.settle()
    t.grab()
    assert any(t.px(i, j) == K for i in range(x + 60, x + 237) for j in range(y + 7, y + 19))
    win.change_property(t.d.intern_atom("_NET_WM_NAME"), t.d.intern_atom("UTF8_STRING"), 8, ("長" * 200).encode())
    t.settle()
    t.check(x, y, [(W, 9 + 2, 6, 302 - 27, 6), (W, 302 - 25, 5, 302 - 25, 19), (D, 279, 4, 284, 19)])


@test()
def tiny_window(t):
    win = t.window(5, 5, "tiny", fixed=True)
    eq(t.frame(win)[2:], (7, 28))


@test()
def restart(t):
    t.wm.send_signal(signal.SIGTERM)
    t.wm.wait(10)
    t.wm = None
    win = t.window(200, 100, "already", pos=(120, 130))
    other = t.window(200, 100, "other", pos=(140, 150))
    hidden = t.root.create_window(0, 0, 10, 10, 0, X.CopyFromParent)
    for _ in range(2):
        t.start_wm()
        eq(t.frame(win), (119, 108, 202, 141))
        eq(hidden.query_tree().parent, t.root)
        eq(t.stack(win, other), [win, other])
        t.wm.send_signal(signal.SIGTERM)
        eq(t.wm.wait(10), 0)
        g = win.get_geometry()
        eq((win.query_tree().parent, g.x, g.y), (t.root, 120, 130))
        eq(win.get_attributes().map_state, X.IsViewable)
    t.wm = None


@test()
def second_instance(t):
    p = subprocess.run([WM], env=t.env(), stderr=subprocess.PIPE, timeout=10)
    eq(p.returncode, 1)
    old = t.wm
    win = t.window(200, 100)
    t.start_wm("-replace")
    eq(old.wait(10), 0)
    wait(lambda: win.query_tree().parent != t.root, "引き継いだウィンドウに枠がない")


@test()
def vanishing_windows(t):
    """すぐに消えるウィンドウを続けて開いても落ちない"""
    for i in range(60):
        other = display.Display(t.name)
        w = other.screen().root.create_window(0, 0, 50, 50, 0, X.CopyFromParent)
        w.map()
        other.flush()
        if i % 2:
            other.sync()
        other.close()
    t.settle(0.5)
    win = t.window()
    assert win.query_tree().parent != t.root


@test(1, 2)
def xterm_and_xclock(t):
    t.run("xterm", "-title", "端末")
    t.run("xclock")
    def managed():
        return [c for f in t.root.query_tree().children for c in f.query_tree().children
                if c.get_wm_class() and c.get_wm_class()[1] in ("XTerm", "XClock")]
    wait(lambda: len(managed()) == 2, "xterm と xclock に枠が付かない")


@test(1, 2)
def desktop(t):
    s = t.s
    r = []
    for y in (0, 31, 62):
        r += [(W, 0, y, 20, y), (W, 22, y, 43, y), (W, 0, y, 0, y + 28), (K, 44, y, 44, y + 29), (K, 0, y + 29, 44, y + 29),
              (K, 1, y + 30, 44, y + 30), (D, 1, y + 1, 2, y + 28)]
    t.check(0, 0, r + [(K, 21, 62, 21, 90), (W, 22, 62, 22, 90)])
    t.grab()
    light = sum(t.px((200 + i) * s, (200 + j) * s) == L for i in range(16) for j in range(16))
    dark = sum(t.px((200 + i) * s, (200 + j) * s) == D for i in range(16) for j in range(16))
    eq((light, dark), (80, 176))
    win = t.window(2000, 2000, "大きい", pos=(0, 0))     # どのウィンドウよりも前にある
    t.check(0, 0, r[:6])
    eq(t.focus(), win.id)


def menu_rect(t):
    """開いているメニューの (x, y, 幅, 高さ)。最前面のウィンドウがメニュー"""
    g = t.root.query_tree().children[-1].get_geometry()
    return g.x, g.y, g.width, g.height


@test(1, 2)
def menu_looks(t):
    s = t.s
    t.move(22 * s, 15 * s)
    t.press(3)
    x, y, w, h = menu_rect(t)
    eq((x, y, w, h), (18 * s, 23 * s, 154 * s, (len(LOGO) * 16 + 4) * s))
    t.move(60 * s, (23 + 2 + 16 + 8) * s)              # 2 行目
    t.grab()
    px = lambda i, j: t.px(x + i * s, y + j * s)
    eq([px(i, 1) for i in range(1, 152)], [W] * 151)
    eq([px(1, j) for j in range(1, 146)], [W] * 145)
    eq([px(i, 146) for i in range(1, 153)], [K] * 152)
    eq([px(152, j) for j in range(2, 147)], [K] * 145)
    eq({px(i, 18) for i in range(2, 13)}, {D})
    eq({px(i, 33) for i in range(80, 152)}, {D})
    eq({px(i, 34) for i in range(2, 152)}, {L})
    edge = [px(i, 0) for i in range(153)]
    runs = [len(r) for r in "".join("K" if c == K else "W" for c in edge).replace("KW", "K W").replace("WK", "W K")
            .split()]
    eq(set(runs[1:-1]), {4})
    eq(set(edge), {K, W})
    time.sleep(0.25)
    t.grab()
    assert edge != [px(i, 0) for i in range(153)], "破線が流れていない"
    t.move(400 * s, 300 * s)
    t.release(3)
    assert t.root.query_tree().children[-1].get_geometry().width == 45 * s, "メニューが閉じていない"


@test()
def menu_in_corner(t):
    t.move(767, 511)
    t.press(3)
    x, y, w, h = menu_rect(t)
    eq((x + w, y + h), (768, 512))
    t.move(100, 100)
    t.release(3)


@test()
def menu_click_stays(t):
    """動かさずに短くクリックすると、開いたまま残る"""
    win = t.window(200, 100, "m", delete=True)
    x, y, w, h = t.frame(win)
    t.move(x + 100, y + 10)
    xtest.fake_input(t.d, X.ButtonPress, 3)
    xtest.fake_input(t.d, X.ButtonRelease, 3)
    t.settle()
    mx, my, mw, mh = menu_rect(t)
    eq((mx, mw, mh), (x + 96, 154, 84))
    t.click(mx + 20, my + 10)                           # 画面全体に広げる
    eq(t.frame(win), (0, 0, 768, 512))
    t.press_menu(100, 10, 16 * 4 + 10)
    msgs = [e for e in (t.d.next_event() for _ in range(t.d.pending_events())) if e.type == X.ClientMessage]
    eq(len(msgs), 1)                                    # 閉じる


@test(1, 2)
def order_arrows(t):
    s = t.s
    a, b, c = (t.window(200 * s, 100 * s, n) for n in "abc")
    t.click(10 * s, 75 * s)
    eq(t.stack(a, b, c), [b, c, a])
    eq(t.focus(), a.id)
    t.click(33 * s, 75 * s)
    eq(t.stack(a, b, c), [a, b, c])
    eq(t.focus(), c.id)


@test()
def menu_over_pointer(t):
    """画面の端で、押した位置にメニューが重なっても、動かさずに離しただけでは選ばない"""
    win = t.window(200, 100, "big", delete=True)
    t.wm.send_signal(signal.SIGTERM)
    t.wm.wait(10)
    win.set_wm_normal_hints(flags=0)
    win.configure(x=0, y=0, width=766, height=471)
    t.start_wm()
    win.configure(x=0, y=0)
    t.settle()
    while t.d.pending_events():
        t.d.next_event()
    t.move(760, 505)
    t.press(3)
    time.sleep(0.5)
    mx, my, mw, mh = menu_rect(t)
    assert mx <= 760 < mx + mw and my <= 505 < my + mh, "メニューが重なっていない"
    t.release(3)
    for _ in range(2):                      # 短くクリックして開いたままにし、もう一度クリックする
        for kind in (X.ButtonPress, X.ButtonRelease):
            xtest.fake_input(t.d, kind, 3)
        t.settle()
    assert not any(e.type == X.ClientMessage for e in (t.d.next_event() for _ in range(t.d.pending_events())))
    t.settle()
    for kind in (X.ButtonPress, X.ButtonRelease):
        xtest.fake_input(t.d, kind, 3)
    t.d.sync()
    time.sleep(0.3)
    t.press(3)                              # すぐ押した 2 回目は、長く押していても選ばない
    time.sleep(0.4)
    t.release(3)
    t.settle()
    assert not any(e.type == X.ClientMessage for e in (t.d.next_event() for _ in range(t.d.pending_events())))
    for wait in (0.7, 0):                   # 間をおけば、動かさなくても選べる
        for kind in (X.ButtonPress, X.ButtonRelease):
            xtest.fake_input(t.d, kind, 3)
        t.settle()
        time.sleep(wait)
    assert any(e.type == X.ClientMessage for e in (t.d.next_event() for _ in range(t.d.pending_events())))


@test()
def small_maximized(t):
    """最大サイズの小さいウィンドウを広げても、左端のアイコンの後ろに隠れない"""
    win = t.window(40, 30, "s", pos=(300, 200))
    win.set_wm_normal_hints(flags=Xutil.PMaxSize | Xutil.PMinSize, max_width=40, max_height=30, min_width=20, min_height=20)
    t.settle()
    x, y, w, h = t.frame(win)
    t.move(x + w - 10, y + h - 10)
    t.double()
    eq(t.frame(win)[:2], (45 + 16 - w, 0))


@test()
def title_beside_launcher(t):
    """タイトルバーが左端のアイコンの後ろにすべて隠れる位置には置けない"""
    win = t.window(200, 100, "w", pos=(100, 100))
    t.drag(275, 110, 5, 12)
    x, y, w, _ = t.frame(win)
    eq((x + w, y), (45 + 16, 2))
    small = t.window(40, 30, "s", pos=(0, 0))
    eq(t.frame(small)[:2], (45 + 16 - 42, 0))
    small.configure(x=0, y=20)
    t.settle()
    eq(t.frame(small)[:2], (45 + 16 - 42, 20))


@test()
def big_scale_menu(t):
    """倍率が大きくても、メニューはモニターに収まる"""
    u = Session(scale=8, size="768x512")
    try:
        u.move(700, 500)
        u.press(3)
        x, y, w, h = menu_rect(u)
        assert x >= 0 and y >= 0 and x + w <= 768 and y + h <= 512, (x, y, w, h)
    finally:
        u.close()


@test()
def keys_switch(t):
    a, b, c = (t.window(150, 80, n, pos=(60 + i * 200, 100)) for i, n in enumerate("abc"))
    eq(t.focus(), c.id)
    t.key("Alt_L", "Tab")
    eq(t.focus(), b.id)
    t.key("Alt_L", "Tab")                               # 直前の 2 つを行き来する
    eq(t.focus(), c.id)
    def twice():
        x, y, w, h = menu_rect(t)                       # 画面の中央に一覧が出る
        eq((abs(x + w // 2 - 384) <= 1, abs(y + h // 2 - 256) <= 1), (True, True))
        eq(t.focus() in (a.id, b.id), False)
        t.key("Tab")
    t.key("Alt_L", "Tab", hold=twice)
    eq(t.focus(), a.id)
    eq(t.stack(a, b, c), [b, c, a])
    t.key("Alt_L", "Shift_L", "Tab")
    eq(t.focus(), b.id)
    t.key("Alt_L", "Tab", hold=lambda: t.key("Escape"))
    eq(t.focus(), b.id)
    t.key("Alt_L", "Tab", hold=lambda: (a.destroy(), t.settle()))      # 途中でウィンドウが消える
    eq(t.focus(), b.id)


@test()
def keys_with_locks(t):
    """NumLock と CapsLock が有効でも、キーの割り当てが使える"""
    a = t.window(150, 80, "a", pos=(60, 100))
    b = t.window(150, 80, "b", pos=(300, 100))
    want = [a, b]
    for lock in ("Num_Lock", "Caps_Lock"):
        t.key(lock)
        t.key("Alt_L", "Tab")
        eq(t.focus(), want[0].id)
        want.reverse()


@test()
def keys_window(t):
    win = t.window(200, 100, "w", pos=(100, 100), delete=True)
    at = t.frame(win)
    t.key("Alt_L", "F10")
    eq(t.frame(win), (0, 0, 768, 512))
    t.key("Alt_L", "F10")
    eq(t.frame(win), at)
    t.key("Alt_L", "F11")
    g = win.get_geometry()
    eq((g.width, g.height, t.frame(win)[:2]), (768, 512, (0, 0)))
    t.key("Alt_L", "F11")
    eq(t.frame(win), at)
    t.key("Alt_L", "F7")
    for k in ("Right", "Right", "Down", "Return"):
        t.key(k)
    eq(t.frame(win)[:2], (116, 108))
    t.key("Alt_L", "F8")
    for k in ("Right", "Down", "Down", "Return"):
        t.key(k)
    eq(t.frame(win)[2:], (at[2] + 8, at[3] + 16))
    t.key("Alt_L", "F7")
    t.key("Left")
    t.key("Escape")                                     # 取り消し
    eq(t.frame(win)[:2], (116, 108))
    while t.d.pending_events():
        t.d.next_event()
    t.key("Alt_L", "F4")
    assert any(e.type == X.ClientMessage for e in (t.d.next_event() for _ in range(t.d.pending_events())))


@test()
def keys_menu(t):
    win = t.window(200, 100, "w", pos=(100, 100))
    at = t.frame(win)
    t.key("Alt_L", "space")                             # 画面全体、左半分、右半分に広げる、隠す、閉じる
    t.key("Return")
    eq(t.frame(win), (0, 0, 768, 512))
    t.key("Alt_L", "space")
    t.key("Escape")
    t.key("Alt_L", "F10")
    eq(t.frame(win), at)
    n = len(t.root.query_tree().children)
    t.key("Alt_L", "F2")
    x, y, w, h = menu_rect(t)
    eq((x, y, len(t.root.query_tree().children)), (45, 8, n + 1))
    t.key("Up")                                         # 一番上から上へ動かすと、一番下 (終了)
    t.key("Return")
    logout(t)
    eq(t.wm.wait(10), 0)
    t.start_wm()


@test(1, 2)
def long_press(t):
    s = t.s
    win = t.window(200 * s, 100 * s, "w", pos=(200 * s, 100 * s), delete=True)
    n = len(t.root.query_tree().children)
    for x, y, rows in ((300, 110, 5), (700, 400, 3), (22, 15, len(LOGO))):     # タイトル、背景、左端のアイコン
        t.move(x * s, y * s)
        t.press()
        t.move((x + 1) * s, y * s)                      # 指は少し揺れる
        time.sleep(0.8)
        eq(len(t.root.query_tree().children), n + 1)
        eq(menu_rect(t)[3], (rows * 16 + 4) * s)
        t.release()
        eq(len(t.root.query_tree().children), n + 1)    # 離しても開いたまま
        time.sleep(0.6)
        t.click(500 * s, 20 * s)                        # 外を押すと閉じる
        eq(len(t.root.query_tree().children), n)
    eq(t.frame(win)[:2], (200 * s, 100 * s))
    t.move(300 * s, 110 * s)                            # 動かしたときは開かない
    t.press()
    t.move(330 * s, 130 * s)
    time.sleep(0.8)
    t.release()
    eq((t.frame(win)[:2], len(t.root.query_tree().children)), ((230 * s, 120 * s), n))
    t.move(330 * s, 130 * s)                            # 押したまま項目まで動かして離すと、選ばれる
    t.press()
    time.sleep(0.8)
    mx, my, _, _ = menu_rect(t)
    t.move(mx + 20 * s, my + 10 * s)
    t.release()
    eq(t.frame(win), (0, 0, 768 * s, 512 * s))


def with_config(text, body, files={}, **kw):
    with tempfile.TemporaryDirectory() as tmp:
        for name, data in files.items():
            with open(os.path.join(tmp, name), "w") as f:
                f.write(data)
        path = os.path.join(tmp, "config")
        with open(path, "w") as f:
            f.write(text.replace("@", tmp))
        u = Session(wm_args=("-config", path), **kw)
        try:
            body(u, tmp)
        finally:
            u.close()


@test()
def switch_while_busy(t):
    """WM が処理する前に Alt を離していても、Tab を押した回数だけ進む"""
    wins = [t.window(150, 80, n, pos=(60 + i * 160, 100)) for i, n in enumerate("abcd")]
    codes = [t.d.keysym_to_keycode(XK.string_to_keysym(n)) for n in ("Alt_L", "Tab")]
    for times, want in ((2, 1), (1, 3), (3, 0)):
        os.kill(t.wm.pid, signal.SIGSTOP)
        xtest.fake_input(t.d, X.KeyPress, codes[0])
        for _ in range(times):
            xtest.fake_input(t.d, X.KeyPress, codes[1])
            xtest.fake_input(t.d, X.KeyRelease, codes[1])
        xtest.fake_input(t.d, X.KeyRelease, codes[0])
        t.d.sync()
        os.kill(t.wm.pid, signal.SIGCONT)
        t.settle(0.3)
        eq(t.focus(), wins[want].id)


@test()
def switch_from_modal(t):
    """モーダルなウィンドウに遮られた親は、選んでも切り替わらないので一覧に載せない"""
    b = t.window(150, 80, "b", pos=(60, 100))
    a = t.window(150, 80, "a", pos=(260, 100))
    m = t.window(100, 60, "m", dialog=a, pos=(300, 300))
    change_state(t, m, 1, "MODAL")
    eq(t.focus(), m.id)
    t.key("Alt_L", "Tab")
    eq(t.focus(), b.id)
    t.key("Alt_L", "Tab")
    eq(t.focus(), m.id)
    t.key("Alt_L", "Shift_L", "Tab")
    eq(t.focus(), b.id)


@test()
def config_file(t):
    bdf = """STARTFONT 2.1
FONTBOUNDINGBOX 6 12 0 -2
CHARSET_REGISTRY "ISO10646"
FONT_ASCENT 10
STARTCHAR A
ENCODING 65
DWIDTH 6 0
BBX 6 12 0 -2
BITMAP
""" + "FC\n" * 12 + "ENDCHAR\nENDFONT\n"
    def body(u, tmp):
        win = u.window(300, 100, "A", pos=(100, 100))
        u.grab()
        x, y, w, h = u.frame(win)
        eq(sum(u.px(i, j) == (255, 0, 0) for i in range(x, x + w) for j in range(y, y + 20)) >= 72, True)
        wait(lambda: os.path.exists(tmp + "/started"), "startup のコマンドが動かない")
        u.key("Control_L", "F5")
        wait(lambda: os.path.exists(tmp + "/key"), "bind のコマンドが動かない")
        u.key("Alt_L", "F10")
        eq(u.frame(win), (45, 0, 768 - 45, 512))        # 左端のアイコンを避ける
        u.key("Alt_L", "F10")
        u.key("Alt_L", "F4")                            # 割り当てを外した
        n = len(u.root.query_tree().children)
        u.key("Alt_L", "Shift_L", "Tab", hold=lambda: eq(len(u.root.query_tree().children), n))  # 別の名前で外した
        eq(win.get_attributes().map_state, X.IsViewable)
        u.press_menu(22, 45, 10)                        # X68000 本体のメニュー
        wait(lambda: os.path.exists(tmp + "/menu"), "menu のコマンドが動かない")
        u.press_menu(700, 450, 16 * 3 + 10)             # 背景のメニュー。整頓などの下に足す
        wait(lambda: os.path.exists(tmp + "/desk"), "背景のメニューのコマンドが動かない")
        os.remove(tmp + "/started")
        u.press_menu(22, 15, LOGO["再起動"])               # 再起動では startup を実行しない
        time.sleep(1)
        u.settle()
        eq((u.wm.poll(), os.path.exists(tmp + "/started")), (None, False))
    with_config("""# 試験
color black #ff0000
font @/a.bdf
font @/b.bdf
startup touch @/started
bind Ctrl+F5 exec touch @/key
bind Alt+F4 none
bind Alt+Shift+ISO_Left_Tab none
maximize-beside-icons yes
menu apps "試験 1" touch @/menu
menu desktop 試験2 touch @/desk
""", body, files={"a.bdf": bdf, "b.bdf": bdf.replace("FC\n", "00\n")})  # 先に書いたフォントを使う


@test()
def maximize_beside_by_default(t):
    """設定ファイルがなければ、最大化したウィンドウは左端のアイコンの右に収まる"""
    t.wm.send_signal(signal.SIGTERM)
    t.wm.wait(10)
    with tempfile.TemporaryDirectory() as tmp:
        t.wm_env = dict(t.env(), XDG_CONFIG_HOME=tmp)
        t.start_wm()
        win = t.window(300, 100, "A", pos=(100, 100))
        t.key("Alt_L", "F10")
        eq(t.frame(win), (45, 0, 768 - 45, 512))


@test()
def config_errors(t):
    """書き方の違う行は、場所と理由を出して読み飛ばす"""
    with tempfile.NamedTemporaryFile("w", suffix=".conf") as f:
        f.write("nothing 1\ncolor red #112233\ncolor black #-1-1-1\nbind Alt+Foo next\nbind Alt+x fly\nscale 9\n"
                "menu apps\nfont /nonexistent\nbind Alt+x exec\nstartup\nscale 2 3\nbind Alt+F4 none x\ncolor black \"#112233\n\n")
        f.flush()
        p = subprocess.run([t.wm_path, "-config", f.name, "-app", "about"], env=dict(t.env(), DISPLAY=":none"),
                           capture_output=True, text=True)
        eq(p.returncode, 1)
        t.wm.send_signal(signal.SIGTERM)
        t.wm.wait(10)
        with open(f.name + ".err", "w+") as err:
            wm = subprocess.Popen([t.wm_path, "-config", f.name], env=t.env(), stderr=err)
            time.sleep(1)
            wm.send_signal(signal.SIGTERM)
            eq(wm.wait(10), 0)
            err.seek(0)
            lines = err.read().splitlines()
        os.remove(f.name + ".err")
    eq([l.split(":")[2] for l in lines if f.name in l], [str(i) for i in range(1, 14)])
    t.start_wm()


def xsettings(u):
    owner = u.d.get_selection_owner(u.d.intern_atom("_XSETTINGS_S0"))
    if not owner:
        return None
    a = u.d.intern_atom("_XSETTINGS_SETTINGS")
    b = bytes(owner.get_full_property(a, a).value)
    n, at, out = int.from_bytes(b[8:12], "little"), 12, {}
    for _ in range(n):
        l = int.from_bytes(b[at + 2:at + 4], "little")
        name = b[at + 4:at + 4 + l].decode()
        at += 4 + (l + 3 & ~3) + 4
        out[name] = int.from_bytes(b[at:at + 4], "little")
        at += 4
    return out


@test(1, 2)
def announce_scale(t):
    rm = t.d.intern_atom("RESOURCE_MANAGER")
    def res():
        p = t.root.get_full_property(rm, Xatom.STRING)
        return bytes(p.value).decode() if p else ""
    def stop():
        t.wm.send_signal(signal.SIGTERM)
        eq(t.wm.wait(10), 0)
        t.settle()
    if t.s == 1:                                        # 等倍では何もしない
        eq((xsettings(t), res()), (None, ""))
        return
    want = {"Gdk/UnscaledDPI": 96 * 1024, "Gdk/WindowScalingFactor": 2, "Xft/DPI": 192 * 1024}
    eq(xsettings(t), want)
    assert "Xft.dpi:\t192\n" in res()
    stop()
    eq((xsettings(t), res()), (None, ""))
    t.root.change_property(rm, Xatom.STRING, 8, b"XTerm*foo: 1\nXft.dpi: 110")      # 利用者の指定には触らない
    t.settle()
    t.start_wm()
    eq((xsettings(t), res()), (want, "XTerm*foo: 1\nXft.dpi: 110"))
    stop()
    t.root.change_property(rm, Xatom.STRING, 8, b"XTerm*foo: 1")
    t.settle()
    t.start_wm()
    t.wm.kill()                                         # 異常終了で残った行は、次の起動と終了で消える
    t.wm.wait()
    t.settle()
    t.start_wm()
    eq(res().count("192"), 1)
    stop()
    eq(res(), "XTerm*foo: 1")
    mine = t.root.create_window(0, 0, 1, 1, 0, X.CopyFromParent)       # デスクトップ環境が提供しているとき
    sel = t.d.intern_atom("_XSETTINGS_S0")
    mine.set_selection_owner(sel, X.CurrentTime)
    t.settle()
    t.start_wm()
    eq((t.d.get_selection_owner(sel).id, res()), (mine.id, "XTerm*foo: 1"))


@test()
def scale_follows_monitor(t):
    u = Session(scale=0, size="1920x1280", start=False)
    def width():
        try:
            return win.query_tree().parent != u.root and u.frame(win)[2]
        except (error.BadWindow, error.BadDrawable):    # 再起動の間に、枠がなくなった
            return None
    def monitor(dpi):
        mm = round(1920 * 25.4 / dpi)
        subprocess.run(["xrandr", "--setmonitor", "eDP-1", f"1920/{mm}x1280/{mm * 2 // 3}+0+0", "screen"], env=u.env(),
                       check=True, stdout=subprocess.DEVNULL)
    try:
        monitor(96)
        u.start_wm()
        win = u.window(200, 100, pos=(300, 300))
        eq(u.frame(win)[2], 202)
        subprocess.run(["xrandr", "--delmonitor", "eDP-1"], env=u.env(), check=True)
        monitor(220)
        wait(lambda: width() == 204, "倍率が変わらない")
        eq((u.wm.poll(), xsettings(u)["Gdk/WindowScalingFactor"]), (None, 2))
        subprocess.run(["xrandr", "--delmonitor", "eDP-1"], env=u.env(), check=True)
        monitor(96)
        wait(lambda: width() == 202, "倍率が戻らない")
        u.settle(0.5)
        change_state(u, win, 1, *MAX)                   # 最大化してから動かしたものは、枠が太くなっても画面に収める
        u.drag(400, 10, 380, 60)
        subprocess.run(["xrandr", "--delmonitor", "eDP-1"], env=u.env(), check=True)
        monitor(220)
        wait(lambda: win.query_tree().parent != u.root and (xsettings(u) or {}).get("Gdk/WindowScalingFactor") == 2, "倍率が変わらない")
        u.settle(0.5)
        x, y, w, h = u.frame(win)
        assert w > 1500 and x >= 0 and y >= 0 and x + w <= 1920 and y + h <= 1280, u.frame(win)
        subprocess.run(["xrandr", "--delmonitor", "eDP-1"], env=u.env(), check=True)
        monitor(96)
        wait(lambda: (xsettings(u) or {}).get("Gdk/WindowScalingFactor") == 1, "倍率が戻らない")
        u.settle(0.5)                                   # GTK は、知らせがなくなっても前の倍率のままにする
        eq(xsettings(u)["Gdk/WindowScalingFactor"], 1)
        assert not u.root.get_full_property(u.d.intern_atom("RESOURCE_MANAGER"), Xatom.STRING)
    finally:
        u.close()


@test()
def scale_floor_on_primary(t):
    """倍率の上限は、画面全体ではなく、主なモニターの幅で決める"""
    u = Session(scale=0, size="1920x1280", start=False)
    subprocess.run(["xrandr", "--setmonitor", "*P", "1000/264x1280/338+0+0", "screen"], env=u.env(), check=True,
                   stdout=subprocess.DEVNULL)
    u.root.change_property(u.d.intern_atom("RESOURCE_MANAGER"), Xatom.STRING, 8, b"Xft.dpi:\t192\n")
    u.settle()
    try:
        u.start_wm()
        eq(u.frame(u.window(200, 100))[2], 202)
    finally:
        u.close()


@test()
def announce_off(t):
    """倍率を知らせない設定に変えて再起動すると、1 倍だと 1 回だけ知らせる"""
    def body(u, tmp):
        eq(xsettings(u)["Gdk/WindowScalingFactor"], 2)
        with open(tmp + "/config", "w") as f:
            f.write("announce-scale no\n")
        for want in ({"Gdk/UnscaledDPI": 96 * 1024, "Gdk/WindowScalingFactor": 1, "Xft/DPI": 96 * 1024}, None):
            u.press_menu(22, 15, LOGO["再起動"])
            time.sleep(0.7)
            u.settle()
            eq(xsettings(u), want)
    with_config("", body, scale=2)


@test(2)
def dpi_after_merge(t):
    """xrdb -merge で目印の行が消えても、書き足した Xft.dpi を取り除く"""
    rm = t.d.intern_atom("RESOURCE_MANAGER")
    t.root.change_property(rm, Xatom.STRING, 8, b"XTerm*foo:\t1\nXft.dpi:\t192\n")
    t.settle()
    t.wm.send_signal(signal.SIGTERM)
    eq(t.wm.wait(10), 0)
    t.settle()
    eq(bytes(t.root.get_full_property(rm, Xatom.STRING).value), b"XTerm*foo:\t1\n")
    t.start_wm()
    now = bytes(t.root.get_full_property(rm, Xatom.STRING).value)
    assert b"Xft.dpi:\t192\n" in now, now
    t.root.change_property(rm, Xatom.STRING, 8, now.replace(b"192", b"288"))    # 利用者が値を変えたら残す
    t.settle()
    now = b"XTerm*foo:\t1\n! s-x-window\nXft.dpi:\t288\nMyApp.label:\tHello! s-x-window\nMyApp.color:\tblue\n"    # 目印と紛らわしい行
    for _ in range(2):                                  # 次に起動した後も残す
        stop_wm(t)
        eq(bytes(t.root.get_full_property(rm, Xatom.STRING).value), b"XTerm*foo:\t1\nXft.dpi:\t288\n")
        t.start_wm()
    t.root.change_property(rm, Xatom.STRING, 8, now)
    stop_wm(t)
    t.start_wm()
    stop_wm(t)
    eq(bytes(t.root.get_full_property(rm, Xatom.STRING).value), now)
    t.start_wm()


@test()
def unmap_gravity(t):
    """属性 win_gravity が UnmapGravity のウィンドウも、大きさを変えて消えない"""
    win = toplevel(t, w=200, h=100, win_gravity=0)
    win.configure(width=260, height=140)
    t.settle()
    eq((t.frame(win)[2:], win.get_attributes().map_state, client_list(t)), ((262, 181), X.IsViewable, [win.id]))
    x, y, w, h = t.frame(win)
    t.drag(x + w - 8, y + h - 8, x + w + 22, y + h + 12)
    eq((t.frame(win)[2:], win.get_attributes().map_state), ((w + 30, h + 20), X.IsViewable))
    field = win.create_window(10, 10, 50, 20, 0, X.CopyFromParent)      # 入力欄のフォーカスが枠に移ったままにならない
    field.map()
    t.d.sync()
    field.set_input_focus(X.RevertToParent, X.CurrentTime)
    t.settle()
    win.configure(width=280, height=150)
    t.settle()
    assert t.focus() in (win.id, field.id), t.focus()
    os.kill(t.wm.pid, signal.SIGSTOP)                   # 終わる直前に大きさを変えても消えない
    win.configure(width=300, height=160)
    t.d.sync()
    t.wm.send_signal(signal.SIGTERM)
    os.kill(t.wm.pid, signal.SIGCONT)
    eq(t.wm.wait(10), 0)
    eq(win.get_attributes().map_state, X.IsViewable)
    t.start_wm()


@test()
def center_gravity_steps(t):
    """中央を基準に 1 画素ずつ大きさを変えても、ずれがたまらない"""
    win = t.window(100, 100, "c", pos=(300, 200), win_gravity=X.CenterGravity)
    x, y, _, _ = t.frame(win)
    for n in range(101, 121):
        win.configure(width=n, height=n)
        t.d.sync()
    t.settle()
    eq(t.frame(win)[:2], (x - 10, y - 10))


@test()
def aspect_over_frame_minimum(t):
    """枠の最小の幅と縦横比が両立しなければ、縦横比を守る"""
    win = t.root.create_window(200, 20, 40, 400, 0, X.CopyFromParent)
    win.set_wm_normal_hints(flags=Xutil.PAspect | Xutil.PMaxSize, max_width=500, max_height=400,
                            min_aspect={"num": 1, "denum": 10}, max_aspect={"num": 1, "denum": 10})
    win.map()
    t.settle()
    x, y, w, h = t.frame(win)
    t.drag(x + w - 8, y + h - 8, x + w - 8, y + h - 108)
    g = win.get_geometry()
    eq((g.width * 10, g.height < 400), (g.height, True))


@test()
def aspect_with_keys(t):
    """キーボードのサイズ変更でも、枠の最小の幅より縦横比を優先する。範囲が逆の縦横比は無視する"""
    win = t.root.create_window(200, 20, 40, 400, 0, X.CopyFromParent)
    win.set_wm_normal_hints(flags=Xutil.PAspect | Xutil.PMaxSize, max_width=500, max_height=400,
                            min_aspect={"num": 1, "denum": 10}, max_aspect={"num": 1, "denum": 10})
    win.map()
    t.settle()
    last = 400
    for keys in (["Left"], ["Left", "Left"]):
        t.key("Alt_L", "F8")
        for k in keys:
            t.key(k)
        t.key("Return")
        g = win.get_geometry()
        eq((g.width * 10, g.height < last), (g.height, True))
        last = g.height
    win.destroy()
    win = t.root.create_window(200, 20, 200, 100, 0, X.CopyFromParent)
    win.set_wm_normal_hints(flags=Xutil.PAspect | Xutil.PMaxSize, max_width=200, max_height=400,
                            min_aspect={"num": 3, "denum": 1}, max_aspect={"num": 1, "denum": 1})
    win.map()
    t.settle()
    t.key("Alt_L", "F8")
    t.key("Right")
    t.key("Return")
    g = win.get_geometry()
    eq((g.width, g.height), (200, 100))


@test()
def many_modals(t):
    """同じグループにモーダルなウィンドウがたくさんあっても、待たせない"""
    state = [t.d.intern_atom("_NET_WM_STATE_MODAL")]
    for i in range(120):
        w = t.root.create_window(100 + i, 100, 100, 80, 0, X.CopyFromParent)
        w.set_wm_hints(flags=Xutil.WindowGroupHint, window_group=1000)
        w.change_property(t.d.intern_atom("_NET_WM_STATE"), Xatom.ATOM, 32, state)
        w.map()
    t.d.sync()
    wait(lambda: len(client_list(t)) == 120, "開くのに時間がかかる", 30)
    start = time.time()
    t.key("Alt_L", "Tab")
    t.settle(0)
    assert time.time() - start < 3, time.time() - start


@test()
def modals_in_a_circle(t):
    """互いに遮り合っているモーダルなウィンドウは、どれも操作できる"""
    def make(x, group, parent=None):
        w = t.root.create_window(x, 100, 100, 80, 0, X.CopyFromParent)
        w.set_wm_hints(flags=Xutil.WindowGroupHint, window_group=group)
        w.set_wm_normal_hints(flags=Xutil.USPosition)
        if parent:
            w.set_wm_transient_for(parent)
        w.change_property(t.d.intern_atom("_NET_WM_STATE"), Xatom.ATOM, 32, [t.d.intern_atom("_NET_WM_STATE_MODAL")])
        w.map()
        t.settle()
        return w
    g = make(50, 1000)
    c = make(200, 1001, g)
    m = make(350, 1001)
    k = make(500, 1000, m)
    for w in (g, c, m, k, g):
        x, y, _, _ = t.frame(w)
        t.click(x + 50, y + 60)
        eq(t.focus(), w.id)
    seen = []
    for _ in range(4):                                  # 右の矢印でも切り替わる
        t.click(32, 75)
        seen.append(t.focus())
    assert {g.id, c.id} & set(seen) and {m.id, k.id} & set(seen), seen     # どちらの親子も前に出る
    t.click(*(v + 60 for v in t.frame(g)[:2]))
    dock = t.root.create_window(0, 480, 768, 32, 0, X.CopyFromParent)
    dock.change_property(t.d.intern_atom("_NET_WM_WINDOW_TYPE"), Xatom.ATOM, 32,
                         [t.d.intern_atom("_NET_WM_WINDOW_TYPE_DOCK")])
    dock.map()
    t.settle()
    change_state(t, k, 1, "FULLSCREEN")                 # 遮り合っていて g は k を遮らないので、k をパネルより前に出さない
    eq(t.focus(), g.id)
    order = [f.id for f in t.root.query_tree().children]
    assert order.index(k.query_tree().parent.id) < order.index(dock.query_tree().parent.id)


@test()
def frame_menu_as_shown(t):
    """枠のメニューを開いている間に、アプリが自分で最大化しても、表示した項目のとおりにする"""
    win = t.window(200, 100, "w", pos=(200, 100))
    t.click(300, 110, 3)
    mx, my, _, _ = menu_rect(t)
    change_state(t, win, 1, *MAX)
    if menu_rect(t)[:2] == (mx, my):
        t.click(mx + 20, my + 10)                       # 「画面全体に広げる」
    eq(t.frame(win), (0, 0, 768, 512))


@test()
def wheel_keeps_switch(t):
    """Alt+Tab の途中で、一覧の外でホイールを回しても、キーで選んだウィンドウは変わらない"""
    wins = [t.window(60, 40, str(i), pos=(60 + i * 5, 40 + i * 5)) for i in range(35)]
    t.move(760, 500)
    def wheel():
        t.press(5)
        t.release(5)
    t.key("Alt_L", "Tab", hold=wheel)
    eq(t.focus(), wins[-2].id)


@test()
def switch_with_two_modifiers(t):
    """修飾キーが 2 つの割り当てでは、両方を離すまで決まらない"""
    def body(u, tmp):
        a, b, c = (u.window(150, 80, n, pos=(60 + i * 200, 300)) for i, n in enumerate("abc"))
        def rest():
            xtest.fake_input(u.d, X.KeyRelease, u.d.keysym_to_keycode(XK.string_to_keysym("Control_L")))
            u.settle()
            eq(u.focus(), c.id)
        u.key("Control_L", "Alt_L", "Tab", hold=rest)
        eq(u.focus(), b.id)
    with_config("bind Ctrl+Alt+Tab next\n", body)


@test()
def press_beside_launcher(t):
    """左端のアイコンでボタンを押したまま外に出て、ほかのボタンを押しても、メニューは開かない"""
    t.move(22, 15)
    t.press(2)
    t.move(400, 15)
    n = len(t.root.query_tree().children)
    t.press(3)
    eq(len(t.root.query_tree().children), n)
    t.release(3)
    t.release(2)


@test()
def moveresize_out_of_range(t):
    win = t.window(200, 100, "w", pos=(200, 200), motif=0)
    at = t.frame(win)
    t.move(300, 210)
    xtest.fake_input(t.d, X.ButtonPress, 1)
    t.settle()
    t.d.ungrab_pointer(X.CurrentTime)
    for p in (0x7fffffff, 0x80000000):
        message(t, win, "_NET_WM_MOVERESIZE", p, p, 8, 1, 1)
    t.move(330, 230)
    t.release()
    eq((t.wm.poll(), t.frame(win)), (None, at))


@test()
def order_over_restart(t):
    """再起動しても、_NET_CLIENT_LIST は開いた順のまま"""
    wins = [t.window(150, 80, n, pos=(60 + i * 200, 300)) for i, n in enumerate("abc")]
    t.click(100, 360)
    t.press_menu(22, 15, LOGO["再起動"])
    time.sleep(0.7)
    d = t.window(150, 80, "d", pos=(300, 100))
    eq(client_list(t), [w.id for w in (*wins, d)])


@test()
def many_states(t):
    """長い _NET_WM_STATE も、最後まで読む"""
    win = t.root.create_window(100, 100, 200, 100, 0, X.CopyFromParent)
    a = t.d.intern_atom("_NET_WM_STATE")
    win.change_property(a, Xatom.ATOM, 32, [t.d.intern_atom("_NET_WM_STATE_STICKY")] * 1500 +
                        [t.d.intern_atom("_NET_WM_STATE_FULLSCREEN")])
    win.map()
    t.settle()
    eq(t.frame(win), (0, 0, 768, 512))


@test()
def border_width_then_exit(t):
    """起動した後で境界線の幅を変えても、終了したときに外側の左上は動かない"""
    def prepare():
        win = t.root.create_window(300, 200, 200, 100, 0, X.CopyFromParent)
        win.map()
        return win
    win = restart_around(t, prepare)
    win.configure(border_width=7)
    t.settle()
    stop_wm(t)
    g = win.get_geometry()
    eq((g.x, g.y, g.border_width), (300, 200, 7))
    t.start_wm()


@test()
def hidden_while_filled(t):
    """最大化や全画面表示のまま隠して開き直しても、元の大きさに戻せる"""
    for state_names in (MAX, ("FULLSCREEN",), (*MAX, "FULLSCREEN")):
        win = t.window(200, 100, "w", pos=(200, 100))
        change_state(t, win, 1, *state_names)
        win.unmap()
        t.settle()
        win.map()
        t.settle()
        eq(t.frame(win)[2:], (202, 141))
        win.destroy()
        t.settle()


@test()
def hidden_at_exit(t):
    """終わる直前にアプリが隠したウィンドウは、隠したことにする"""
    win = t.window(200, 100, "w", pos=(200, 100))
    os.kill(t.wm.pid, signal.SIGSTOP)
    win.unmap()
    t.d.sync()
    t.wm.send_signal(signal.SIGTERM)
    os.kill(t.wm.pid, signal.SIGCONT)
    eq(t.wm.wait(10), 0)
    p = win.get_full_property(t.d.intern_atom("WM_STATE"), X.AnyPropertyType)
    eq((p is None or p.value[0] == 0, win.get_attributes().map_state), (True, X.IsUnmapped))
    t.start_wm()


@test()
def moved_max_on_smaller_screen(t):
    """最大化してから動かしたウィンドウも、画面が小さくなったら、画面より大きいままにしない"""
    win = t.window(200, 100, "w", pos=(100, 100))
    change_state(t, win, 1, *MAX)
    t.drag(400, 10, 420, 60)
    for args in (["--newmode", "small", "25", "640", "656", "752", "800", "400", "401", "404", "420"],
                 ["--addmode", "screen", "small"], ["--output", "screen", "--mode", "small"]):
        subprocess.run(["xrandr", *args], env=t.env(), check=True)
    t.settle(0.5)
    eq(t.frame(win), (0, 0, 640, 400))                  # サイズ変更ボタンまで見える


@test()
def power_menu_held(t):
    """電源ボタンにメニューを割り当てて押し続けても、開いたメニューは閉じない"""
    with tempfile.TemporaryDirectory() as tmp:
        power_session(t, tmp, "bind XF86PowerOff system-menu\n")
        code = t.d.keysym_to_keycode(XF86_POWER)
        n = len(t.root.query_tree().children)
        xtest.fake_input(t.d, X.KeyPress, code)
        t.settle(1.5)
        got = len(t.root.query_tree().children)
        xtest.fake_input(t.d, X.KeyRelease, code)
        t.settle()
        eq(got, n + 1)
        t.key("Escape")
        t.wm.send_signal(signal.SIGTERM)
        t.wm.wait(10)
    power_end(t)


@test()
def quick_menu_on_inactive(t):
    """アクティブでない枠を、待たずに右クリックしても、次のクリックで項目を選べる"""
    a = t.window(200, 100, "a", pos=(100, 200), delete=True)
    t.window(200, 100, "b", pos=(400, 200))
    while t.d.pending_events():
        t.d.next_event()
    t.move(200, 210)
    xtest.fake_input(t.d, X.ButtonPress, 3)
    xtest.fake_input(t.d, X.ButtonRelease, 3)
    t.settle()
    mx, my, _, _ = menu_rect(t)
    t.click(mx + 20, my + 16 * 4 + 10)                  # 閉じる
    assert any(e.type == X.ClientMessage for e in (t.d.next_event() for _ in range(t.d.pending_events())))


@test()
def menu_needs_own_press(t):
    """メニューを開く前から押していた左ボタンを、項目の上で離しても選ばれない"""
    t.move(22, 15)
    t.press(1)
    xtest.fake_input(t.d, X.ButtonPress, 3)
    xtest.fake_input(t.d, X.ButtonRelease, 3)
    t.settle()
    n = len(t.root.query_tree().children)
    mx, my, _, mh = menu_rect(t)
    eq(mh, len(LOGO) * 16 + 4)                          # メニューが開いている
    t.move(mx + 20, my + LOGO["終了"])                   # 終了
    t.release(1)
    eq((t.wm.poll(), len(t.root.query_tree().children)), (None, n))
    t.move(600, 400)
    t.click(600, 400)


@test()
def menu_closes_when_frame_goes(t):
    """枠のメニューを開いている間に枠がなくなったら、メニューも閉じる"""
    win = t.window(200, 100, "w", pos=(100, 100))
    n = len(t.root.query_tree().children)
    t.click(200, 110, 3)
    wait(lambda: len(t.root.query_tree().children) > n, "メニューが開かない")
    win.change_property(t.d.intern_atom("_MOTIF_WM_HINTS"), t.d.intern_atom("_MOTIF_WM_HINTS"), 32, [2, 0, 0, 0, 0])
    wait(lambda: len(t.root.query_tree().children) == n, "メニューが残っている")


@test()
def menu_second_button(t):
    """開いたままのメニューの項目を右ボタンで押している間に、左ボタンを離しても選ばれない"""
    t.click(22, 15, 3)
    mx, my, _, _ = menu_rect(t)
    t.move(mx + 20, my + LOGO["終了"])                   # 終了
    t.press(3)
    t.press(1)
    t.release(1)
    time.sleep(0.2)
    eq(t.wm.poll(), None)
    t.release(3)
    logout(t)
    eq(t.wm.wait(10), 0)


@test()
def arrange_family(t):
    """広げた親を並べ直すと、子は親の中央に戻り、孫も一緒に動く"""
    a = t.window(200, 100, "a", pos=(147, 125))
    a.set_wm_normal_hints(flags=Xutil.PMaxSize, max_width=400, max_height=300)
    c = t.window(50, 40, "c", dialog=a, pos=(300, 300))
    g = t.window(30, 20, "g", dialog=c, pos=(330, 340))
    t.move(147 + 192, 125 + 131)
    t.double()
    late = t.window(50, 40, "late", dialog=a)
    eq(t.frame(a)[:2], (0, 0))
    t.press_menu(700, 450, 10)
    eq(t.frame(a)[:2], (47, 25))
    ax, ay, aw, ah = t.frame(a)
    for w in (c, late):
        x, y, cw, ch = t.frame(w)
        eq((x, y), (47 + (aw - cw) // 2, 25 + (ah - ch) // 2))
    eq([p - q for p, q in zip(t.frame(g)[:2], t.frame(c)[:2])], [30, 40])


@test()
def broken_saved_size(t):
    """再起動用のプロパティに変な値が書いてあっても使わない"""
    t.wm.terminate()
    t.wm.wait()
    win = t.root.create_window(100, 100, 200, 100, 0, X.CopyFromParent)
    win.change_property(t.d.intern_atom("_SXW_SAVED"), Xatom.CARDINAL, 32, [0x80000000, 0, 200, 100, 0, 0, 0, 0, 0, 0, 0, 0, 0])
    win.map()
    t.d.sync()
    t.start_wm()
    t.settle()
    eq(win.get_geometry().width, 200)
    eq(t.frame(win)[2], 202)
    t.press_menu(700, 450, 10)
    eq(t.frame(win)[:2], (47, 25))


@test()
def menu_stays_in_front(t):
    """メニューを開いている間に最初のウィンドウが開いても、メニューは隠れない"""
    t.move(22, 15)
    t.press(3)
    x, y, _, _ = menu_rect(t)
    menu = t.root.query_tree().children[-1]
    t.window(400, 300, "a", pos=(0, 0))
    eq(t.root.query_tree().children[-1].id, menu.id)
    t.move(400, 400)
    t.release(3)


@test()
def menu_owner_dies(t):
    win = t.window(200, 100, "b", pos=(300, 100))
    n = len(t.root.query_tree().children)
    t.move(400, 110)
    t.press(3)
    t.settle()
    eq(len(t.root.query_tree().children), n + 1)
    win.destroy()
    t.settle()
    eq(len(t.root.query_tree().children), n - 1)        # 枠もメニューもなくなる
    t.release(3)
    t.press_menu(22, 15, 4)


@test()
def menu_other_button(t):
    """右ボタンを押したまま別のボタンを離しても、項目は選ばれない"""
    t.move(22, 15)
    t.press(3)
    mx, my, _, _ = menu_rect(t)
    t.move(mx + 20, my + LOGO["終了"])                   # 終了
    t.click(mx + 20, my + LOGO["終了"])
    eq(t.wm.poll(), None)
    t.move(400, 400)
    t.release(3)


@test()
def menu_then_modal(t):
    """メニューを開いた後でモーダルなウィンドウが開いたら、親は閉じられない"""
    a = t.window(200, 100, "a", pos=(100, 200), delete=True)
    t.move(200, 210)
    for kind in (X.ButtonPress, X.ButtonRelease):
        xtest.fake_input(t.d, kind, 3)
    t.settle()
    mx, my, mw, mh = menu_rect(t)
    m = t.root.create_window(500, 300, 100, 60, 0, X.CopyFromParent)
    m.set_wm_transient_for(a)
    m.set_wm_normal_hints(flags=Xutil.USPosition)
    m.change_property(t.d.intern_atom("_NET_WM_STATE"), Xatom.ATOM, 32, [t.d.intern_atom("_NET_WM_STATE_MODAL")])
    m.map()
    t.settle()
    while t.d.pending_events():
        t.d.next_event()
    t.click(mx + 20, my + 16 * 4 + 10)                  # 閉じる
    assert not any(e.type == X.ClientMessage for e in (t.d.next_event() for _ in range(t.d.pending_events())))
    eq(t.focus(), m.id)


@test()
def menu_from_border(t):
    win = t.window(200, 100, "b", pos=(300, 100))
    x, y, w, h = t.frame(win)
    t.move(x, y + 60)
    t.press(3)
    t.settle()
    eq(menu_rect(t)[2:], (154, 84))
    t.move(5, 400)
    t.release(3)


@test()
def right_click_in_app(t):
    """ボタンを受け取らないアプリの領域で右クリックしても、枠のメニューは開かない"""
    win = t.root.create_window(100, 100, 200, 100, 0, X.CopyFromParent)
    win.set_wm_normal_hints(flags=Xutil.USPosition)
    win.map()
    t.settle()
    n = len(t.root.query_tree().children)
    t.click(200, 170, 3)
    eq(len(t.root.query_tree().children), n)


@test()
def quick_background_click(t):
    """押してすぐ離しても、メニューは次のクリックで閉じる"""
    for _ in range(5):
        t.move(600, 400)
        n = len(t.root.query_tree().children)
        for kind in (X.ButtonPress, X.ButtonRelease):
            xtest.fake_input(t.d, kind, 3)
        t.settle()
        eq(len(t.root.query_tree().children), n + 1)
        t.click(300, 100)
        eq(len(t.root.query_tree().children), n)


@test()
def layers(t):
    """前から NOTIFICATION、左端のアイコン、DOCK、ふつうのウィンドウ"""
    wins = []
    for kind in ("NOTIFICATION", "DOCK", "NORMAL"):
        win = t.root.create_window(0, 0, 100, 40, 0, X.CopyFromParent)
        win.change_property(t.d.intern_atom("_NET_WM_WINDOW_TYPE"), Xatom.ATOM, 32,
                            [t.d.intern_atom("_NET_WM_WINDOW_TYPE_" + kind)])
        win.map()
        t.settle()
        wins.append(t.frame_window(win).id)
    kids = [c.id for c in t.root.query_tree().children]
    icons = [c.id for c in t.root.query_tree().children
             if (lambda g: (g.x, g.y, g.width, g.height))(c.get_geometry()) == (0, 0, 45, 124)]
    eq(len(icons), 1)
    eq(sorted(wins + icons, key=kids.index), [wins[2], wins[1], icons[0], wins[0]])


@test()
def arrange(t):
    a = t.window(200, 100, "a", pos=(400, 300))
    a.set_wm_normal_hints(flags=Xutil.PMaxSize, max_width=500, max_height=300)
    t.move(400 + 192, 300 + 131)            # 広げたウィンドウは、元の大きさに戻して並べる
    t.double()
    eq(t.frame(a), (0, 0, 502, 341))
    b = t.window(200, 100, "b", pos=(420, 10))
    t.press_menu(700, 450, 10)
    eq([t.frame(a), t.frame(b)], [(47, 25, 202, 141), (79, 57, 202, 141)])
    eq(t.focus(), b.id)
    c = t.window(50, 40, "c", dialog=b, pos=(300, 300))
    t.press_menu(700, 450, 10)
    eq(t.frame(c)[:2], (300, 300))          # b が動かないので、子も動かない
    b.configure(x=109, y=87)
    t.settle()
    t.press_menu(700, 450, 10)
    eq([t.frame(b)[:2], t.frame(c)[:2]], [(79, 57), (270, 270)])
    c.set_wm_normal_hints(flags=Xutil.PMaxSize, max_width=400, max_height=300)
    cx, cy, cw, ch = t.frame(c)                 # 広げた子も、元に戻したときに親に付いてくる
    t.move(cx + cw - 10, cy + ch - 10)
    t.double()
    eq(t.frame(c)[:2], (0, 0))
    b.configure(x=109, y=87)
    t.settle()
    t.press_menu(700, 450, 10)
    _, _, w, h = t.frame(c)
    t.move(w - 10, h - 10)
    t.double()
    eq(t.frame(c), (cx - 30, cy - 30, cw, ch))
    c.destroy()
    t.settle()
    d = t.window(100, 60, "d", dialog=t.root)   # 親のないダイアログも、ずらして並べる
    t.press_menu(700, 450, 10)
    eq(t.frame(d)[:2], (111, 89))


@test()
def arrange_keeps_notification(t):
    """整頓では、親と一緒でも、通知はアプリが決めた位置から動かさない"""
    b = t.window(200, 100, "b", pos=(420, 10))
    n = t.root.create_window(600, 400, 100, 40, 0, X.CopyFromParent)
    n.change_property(t.d.intern_atom("_NET_WM_WINDOW_TYPE"), Xatom.ATOM, 32,
                      [t.d.intern_atom("_NET_WM_WINDOW_TYPE_NOTIFICATION")])
    n.set_wm_transient_for(b)
    n.map()
    t.settle()
    def at():
        p = t.root.translate_coords(n, 0, 0)
        return (p.x, p.y)
    eq(at(), (600, 400))
    t.press_menu(300, 450, 10)
    assert t.frame(b)[:2] != (420, 10)
    eq(at(), (600, 400))


@test()
def arrange_restores_client(t):
    """広げたウィンドウを整頓で戻すと、アプリのウィンドウも元の大きさに戻る。刻みに合わない大きさも変えない"""
    a = t.window(203, 101, "a", pos=(400, 300))
    a.set_wm_normal_hints(flags=Xutil.PMaxSize | Xutil.PResizeInc | Xutil.PBaseSize, max_width=500, max_height=300,
                          width_inc=7, height_inc=13, base_width=4, base_height=2)
    t.settle()
    x, y, w, h = t.frame(a)
    t.move(x + w - 10, y + h - 10)
    t.double()
    assert a.get_geometry().width > 203
    t.press_menu(700, 450, 10)
    g = a.get_geometry()
    eq((g.width, g.height), (203, 101))
    eq(t.frame(a)[2:], (w, h))


@test()
def close_all(t):
    a = t.window(200, 100, "a", delete=True)
    b = t.window(200, 100, "b", delete=True)
    t.press_menu(22, 15, LOGO["全クローズ"])
    msgs = [e.window.id for e in (t.d.next_event() for _ in range(t.d.pending_events())) if e.type == X.ClientMessage]
    eq(set(msgs), {a.id, b.id})


@test()
def close_all_spares_documents(t):
    """WM_DELETE_WINDOW のない補助のウィンドウのせいで、同じアプリの書類が確認なしに消えない"""
    u = Session(server=("-maxclients", "2048"))         # 接続の中で使う ID の桁数が変わる
    try:
        for s in (t, u):
            check_close_all(s)
    finally:
        u.close()


def check_close_all(t):
    other = display.Display(t.name)
    doc = t.window(200, 100, "doc", delete=True, d=other)
    t.window(100, 50, "palette", d=other)
    alone = display.Display(t.name)
    t.window(100, 50, "alone", d=alone)
    pair = display.Display(t.name)              # 対応するウィンドウがどれもなければ、何枚あっても閉じる
    t.window(100, 50, "pair1", d=pair)
    t.window(100, 50, "pair2", d=pair)
    t.press_menu(22, 15, LOGO["全クローズ"])
    eq(doc.get_attributes().map_state, X.IsViewable)
    for d in (alone, pair):
        try:
            d.sync()
        except error.ConnectionClosedError:
            continue
        assert False, "対応するウィンドウのないアプリが閉じていない"


@test()
def restart_without_binary(t):
    with tempfile.TemporaryDirectory() as tmp:
        t.wm.send_signal(signal.SIGTERM)
        t.wm.wait(10)
        t.wm_path = os.path.join(tmp, "wm")
        shutil.copy(WM, t.wm_path)
        t.start_wm()
        win = t.window(200, 100, "w", pos=(300, 100))
        os.unlink(t.wm_path)
        t.press_menu(22, 15, LOGO["再起動"])
        time.sleep(0.7)
        eq((t.wm.poll(), t.frame(win)), (None, (300, 100, 202, 141)))


@test()
def launch_app(t):
    t.press_menu(22, 45, MACHINE["時計"])
    wait(lambda: app_window(t, "clock"), "時計が開かない")


@test()
def launch_candidates(t):
    """-display の指定が子にも伝わる。1 つ目の候補がなければ、次の候補を使う"""
    t.wm.send_signal(signal.SIGTERM)
    t.wm.wait(10)
    with tempfile.TemporaryDirectory() as tmp:
        app = os.path.join(tmp, "firefox")
        os.mkdir(os.path.join(tmp, "x-www-browser"))     # 同じ名前のディレクトリは起動できない
        with open(app, "w") as f:
            f.write(f'#!/bin/sh\necho "$DISPLAY $GDK_BACKEND $WAYLAND_DISPLAY" > {tmp}/out.tmp\n/bin/mv {tmp}/out.tmp {tmp}/out\n')
        os.chmod(app, 0o755)
        env = dict(t.env(), PATH=tmp + ":" + FAKE_BIN, WAYLAND_DISPLAY="wayland-9")
        del env["DISPLAY"]
        t.wm_env = env
        t.start_wm("-display", t.name)
        t.press_menu(22, 45, MACHINE["ブラウザ"])
        wait(lambda: os.path.exists(tmp + "/out"), "ブラウザが起動しない")
        with open(tmp + "/out") as f:
            eq(f.read().split(), [t.name, "x11"])


FAKE_WPCTL = r"""#!/bin/sh
# 音量を $STATE に「音量 消音」で持つ wpctl の代わり
[ -n "$SLOW" ] && SLEEP "$SLOW"
read v m < "$STATE"
echo "$*" >> "$STATE.log"
case "$1 $2" in
"set-mute @DEFAULT_AUDIO_SINK@") if [ "$3" = toggle ]; then m=$((1 - m)); else m=$3; fi ;;
"set-volume -l") [ "$4" = @DEFAULT_AUDIO_SINK@ ] || exit 1; n=${5%%%+}; v=$((v + n)); [ $v -gt 100 ] && v=100 ;;
"set-volume @DEFAULT_AUDIO_SINK@") n=${3%%%-}; v=$((v - n)); [ $v -lt 0 ] && v=0 ;;
"get-volume @DEFAULT_AUDIO_SINK@") printf 'Volume: %d.%02d' $((v / 100)) $((v % 100)); [ $m = 1 ] && printf ' [MUTED]'; echo ;;
*) exit 1 ;;
esac
echo "$v $m" > "$STATE"
"""


def write_wpctl(tmp, slow=True):
    with open(tmp + "/wpctl", "w") as f:
        f.write(FAKE_WPCTL.replace("SLEEP", shutil.which("sleep") if slow else ":"))
    os.chmod(tmp + "/wpctl", 0o755)


def volume_session(t, tmp, state="50 0", wpctl=True, slow=""):
    with open(tmp + "/state", "w") as f:
        f.write(state + "\n")
    if wpctl:
        write_wpctl(tmp)
    t.wm.send_signal(signal.SIGTERM)
    t.wm.wait(10)
    # 本物の wpctl を呼ばないように、PATH には偽の wpctl を置いたところだけを入れる
    t.wm_env = dict(t.env(), PATH=tmp + ":" + FAKE_BIN, STATE=tmp + "/state", SLOW=slow, XDG_RUNTIME_DIR=tmp)
    t.start_wm()
    t.settle(0.5)  # キーをグラブするのは、WM_S0 を取った後


def volume_key(t, sym):
    time.sleep(0.05)
    xtest.fake_input(t.d, X.KeyPress, t.d.keysym_to_keycode(sym))
    xtest.fake_input(t.d, X.KeyRelease, t.d.keysym_to_keycode(sym))
    t.d.sync()


def volume_osd(t):
    """表示している音量の窓。なければ None"""
    for c in t.root.query_tree().children:
        a = c.get_attributes()
        g = c.get_geometry()
        if a.override_redirect and a.map_state == X.IsViewable and (g.width, g.height) == (159 * t.s, 40 * t.s):
            return c
    return None


XF86_RAISE, XF86_LOWER, XF86_MUTE = 0x1008FF13, 0x1008FF11, 0x1008FF12
XF86_POWER = 0x1008FF2A


@test(1, 2)
def volume_keys(t):
    """音量キーで wpctl を呼び、画面の下寄りの中央に音量を表示し、しばらくして消す。上げても消音は解かない"""
    s = t.s
    with tempfile.TemporaryDirectory() as tmp:
        volume_session(t, tmp)
        t.move(10, 10)
        volume_key(t, XF86_RAISE)
        wait(lambda: volume_osd(t), "音量が表示されない")
        with open(tmp + "/state") as f:
            eq(f.read().split(), ["55", "0"])
        osd = volume_osd(t)
        g = osd.get_geometry()
        eq((g.x, g.y), ((768 * s - 159 * s) // 2, 512 * s * 3 // 4 - 20 * s))
        t.settle(0.2)
        t.grab()
        # 55% は 20 目盛りのうち 11。11 個目は D、12 個目は W
        x0, y0 = g.x + (8 + 2) * s, g.y + (22 + 2) * s
        eq(t.px(x0 + 10 * 7 * s, y0), D)
        eq(t.px(x0 + 11 * 7 * s, y0), W)
        volume_key(t, XF86_MUTE)
        wait(lambda: open(tmp + "/state").read().split() == ["55", "1"], "消音にならない")
        t.settle(0.2)
        t.grab()
        eq(t.px(x0, y0), L)                 # 消音中の目盛りは L
        volume_key(t, XF86_LOWER)
        wait(lambda: open(tmp + "/state").read().split() == ["50", "1"], "下げられない")
        wait(lambda: not volume_osd(t), "音量の表示が消えない", 5)
        volume_key(t, XF86_RAISE)           # 上げても消音は解かない
        wait(lambda: open(tmp + "/state").read().split() == ["55", "1"], "上げられない")
        volume_key(t, XF86_MUTE)
        wait(lambda: open(tmp + "/state").read().split() == ["55", "0"], "消音を解けない")


@test()
def volume_keys_burst(t):
    """続けて押した分は、前の wpctl が終わってからまとめて変える。押された回数だけ変わる"""
    with tempfile.TemporaryDirectory() as tmp:
        volume_session(t, tmp, "20 0", slow="0.3")
        for _ in range(6):
            volume_key(t, XF86_RAISE)
        wait(lambda: open(tmp + "/state").read().split() == ["50", "0"], "押した回数だけ上がらない")
        with open(tmp + "/state.log") as f:      # 2 回目以降は、まとめて変えている
            assert sum("set-volume" in l for l in f) < 6, "押すたびに wpctl を呼んだ"
        for _ in range(12):
            volume_key(t, XF86_RAISE)
        wait(lambda: open(tmp + "/state").read().split() == ["100", "0"], "100% で止まらない")


@test()
def volume_keys_order(t):
    """wpctl の実行中に「上げる、消音」と押したら、その順に実行して消音で終わる"""
    with tempfile.TemporaryDirectory() as tmp:
        volume_session(t, tmp, "20 0", slow="0.3")
        volume_key(t, XF86_LOWER)
        volume_key(t, XF86_RAISE)
        volume_key(t, XF86_MUTE)
        wait(lambda: open(tmp + "/state").read().split() == ["20", "1"], "押した順に実行しない")
        t.settle(1)
        eq(open(tmp + "/state").read().split(), ["20", "1"])


@test()
def volume_wpctl_hangs(t):
    """wpctl が 5 秒で終わらなければ止め、「変えられない」と表示する。その後のキーはまた使える"""
    with tempfile.TemporaryDirectory() as tmp:
        volume_session(t, tmp, "20 0", slow="30")
        volume_key(t, XF86_LOWER)
        t.settle(4)
        assert not volume_osd(t), "5 秒たつ前に表示した"
        wait(lambda: volume_osd(t), "止めた後に表示しない", 4)
        os.remove(tmp + "/wpctl")
        write_wpctl(tmp, slow=False)
        volume_key(t, XF86_RAISE)
        wait(lambda: open(tmp + "/state").read().split() == ["25", "0"], "止めた後のキーで変わらない")


@test()
def volume_above_menu(t):
    """音量の表示中に開いたメニューより、音量の表示を前に出す"""
    with tempfile.TemporaryDirectory() as tmp:
        volume_session(t, tmp)
        volume_key(t, XF86_RAISE)
        wait(lambda: volume_osd(t), "音量が表示されない")
        osd = volume_osd(t).id
        t.key("Alt_L", "F1")
        kids = [c.id for c in t.root.query_tree().children]
        menus = [c.id for c in t.root.query_tree().children
                 if c.get_attributes().override_redirect and c.get_attributes().map_state == X.IsViewable and c.id != osd
                 and c.get_geometry().height > 50]
        assert menus, "メニューが開かない"
        assert kids.index(osd) > kids.index(menus[-1]), "メニューが音量の表示より前に出た"
        t.key("Escape")


@test()
def volume_above_outline(t):
    """音量の表示中に始めた移動の輪郭より、音量の表示を前に出す"""
    with tempfile.TemporaryDirectory() as tmp:
        volume_session(t, tmp)
        t.window(300, 200, pos=(200, 150))
        t.settle(0.3)
        volume_key(t, XF86_RAISE)
        wait(lambda: volume_osd(t), "音量が表示されない")
        osd = volume_osd(t).id
        t.key("Alt_L", "F7")
        t.key("Down")
        kids = t.root.query_tree().children
        outlines = [c.id for c in kids if c.id != osd and c.get_attributes().override_redirect
                    and c.get_attributes().map_state == X.IsViewable and c.get_geometry().width > 250]
        assert outlines, "輪郭が出ない"
        ids = [c.id for c in kids]
        assert ids.index(osd) > ids.index(outlines[-1]), "輪郭が音量の表示より前に出た"
        t.key("Escape")


@test()
def volume_above_popup(t):
    """音量の表示中にアプリが開いたメニュー (override_redirect) より、音量の表示を前に出す"""
    with tempfile.TemporaryDirectory() as tmp:
        volume_session(t, tmp)
        volume_key(t, XF86_RAISE)
        wait(lambda: volume_osd(t), "音量が表示されない")
        osd = volume_osd(t).id
        pop = t.root.create_window(300, 360, 200, 100, 0, X.CopyFromParent, override_redirect=True)
        pop.map()
        t.settle(0.3)
        ids = [c.id for c in t.root.query_tree().children]
        assert ids.index(osd) > ids.index(pop.id), "アプリのメニューが音量の表示より前に出た"
        pop.configure(stack_mode=X.Above)        # 開いたままのメニューが前に出ても、その前に出す
        t.settle(0.3)
        ids = [c.id for c in t.root.query_tree().children]
        assert ids.index(osd) > ids.index(pop.id), "前に出たアプリのメニューが音量の表示より前にある"


@test()
def volume_without_wpctl(t):
    """wpctl がなければ、変えられないことを表示する。キーを外すと何もしない"""
    with tempfile.TemporaryDirectory() as tmp:
        volume_session(t, tmp, wpctl=False)
        volume_key(t, XF86_RAISE)
        wait(lambda: volume_osd(t), "変えられないことが表示されない")
        t.settle(0.2)
        t.grab()
        g = volume_osd(t).get_geometry()
        eq(t.px(g.x + 8, g.y + 22), L)          # 目盛りの枠を描かない
        eq(open(tmp + "/state").read().split(), ["50", "0"])
        os.makedirs(tmp + "/cfg/s-x-window")
        with open(tmp + "/cfg/s-x-window/config", "w") as f:
            f.write("bind XF86AudioRaiseVolume none\n")
        t.wm.send_signal(signal.SIGTERM)
        t.wm.wait(10)
        t.wm_env = dict(t.wm_env, XDG_CONFIG_HOME=tmp + "/cfg")
        t.start_wm()
        t.settle(0.5)
        volume_key(t, XF86_RAISE)
        t.settle(0.5)
        assert not volume_osd(t), "外したキーで音量を表示した"


@test()
def browser_item(t):
    """X68000 本体のメニューの末尾の「ブラウザ」は、x-www-browser を起動する"""
    t.wm.send_signal(signal.SIGTERM)
    t.wm.wait(10)
    with tempfile.TemporaryDirectory() as tmp:
        with open(tmp + "/x-www-browser", "w") as f:
            f.write(f"#!/bin/sh\n: > {tmp}/out\n")
        os.chmod(tmp + "/x-www-browser", 0o755)
        t.wm_env = dict(t.env(), PATH=tmp + ":" + FAKE_BIN + ":/usr/bin:/bin")
        t.start_wm()
        t.press_menu(22, 45, MACHINE["ブラウザ"])
        wait(lambda: os.path.exists(tmp + "/out"), "ブラウザが起動しない")


@test(1, 2)
def about(t):
    s = t.s
    t.press_menu(22, 15, 10)
    def dialog():
        return [c for f in t.root.query_tree().children for c in f.query_tree().children
                if c.get_wm_class() and c.get_wm_class()[1] == "S-x-window"]
    wait(dialog, "シェル情報が開かない")
    t.settle(0.3)
    x, y, w, h = t.frame(dialog()[0])
    eq((w, h), ((226 + 9) * s, (130 + 27) * s))
    t.check(x, y, dialog_rects(235, 157))
    t.click(x + (5 + 200) * s, y + (23 + 116) * s)      # 確認
    wait(lambda: not dialog(), "「確認」で閉じない")


def app_window(t, name):
    """開いている付属アプリのウィンドウ。なければ None"""
    for f in t.root.query_tree().children:
        try:
            for c in f.query_tree().children + [f]:     # WM が動いていなければ、枠がない
                if c.get_wm_class() == (name, "S-x-window"):
                    return c
        except (error.BadWindow, error.BadDrawable):    # 調べている間に閉じた
            pass
    return None


def open_app(t, name):
    t.run(t.wm_path, "-scale", str(t.s), "-app", name)
    wait(lambda: app_window(t, name), f"{name} が開かない")
    t.settle(0.3)
    return app_window(t, name)


@test(1, 2)
def clock_app(t):
    """時計: 枠の寸法、日付との切り替え、ドラッグでの移動、閉じるボタン"""
    s = t.s
    win = open_app(t, "clock")
    x, y, w, h = t.frame(win)
    eq((w, h), (124 * s, 21 * s))
    edge = [(W, 0, 0, 120, 0), (W, 0, 0, 0, 18), (L, 1, 1, 1, 18), (D, 2, 1, 120, 1), (K, 121, 0, 121, 19),
            (K, 122, 2, 123, 19), (K, 0, 19, 123, 19), (K, 4, 20, 123, 20),
            (K, 15, 2, 103, 2), (K, 15, 2, 15, 16), (D, 16, 3, 102, 3), (D, 16, 3, 16, 16), (D, 102, 3, 102, 16),
            (D, 16, 16, 102, 16), (W, 17, 4, 101, 4), (W, 17, 15, 101, 15), (W, 103, 3, 103, 17), (W, 16, 17, 103, 17),
            (L, 104, 2, 104, 17), (W, 109, 6, 116, 6), (K, 117, 6, 117, 14), (K, 109, 14, 117, 14)]
    t.check(x, y, edge)

    def face():
        t.move(0, 0)
        t.grab()
        return {(i, j) for j in range(5, 15) for i in range(18, 101) if t.px(x + i * s, y + j * s) == K}
    clock = face()
    assert 30 < len(clock) < 300, "時刻が出ない"
    eq((min(i for i, _ in clock) >= 34, max(i for i, _ in clock) <= 92), (True, True))
    t.click(x + 8 * s, y + 10 * s)                      # 丸いボタンで日付に替わる
    t.settle(0.2)
    date = face()
    assert min(i for i, _ in date) < 34, "日付に替わらない"
    t.click(x + 8 * s, y + 10 * s)
    t.settle(0.2)
    assert min(i for i, _ in face()) >= 34, "時刻に戻らない"
    t.move(x + 8 * s, y + 10 * s)                       # ボタンの外で離すと、替わらない
    t.press()
    t.move(x + 60 * s, y + 10 * s)
    t.release()
    t.settle(0.2)
    assert min(i for i, _ in face()) >= 34, "ボタンの外で離したのに替わった"
    t.drag(x + 60 * s, y + 10 * s, x + 160 * s, y + 110 * s)
    t.settle(0.3)
    eq(t.frame(win), (x + 100 * s, y + 100 * s, w, h))
    x, y = x + 100 * s, y + 100 * s
    t.check(x, y, edge)
    t.click(x + 112 * s, y + 10 * s)
    wait(lambda: not app_window(t, "clock"), "閉じるボタンで閉じない")


def clipboard(t):
    """クリップボードの文字列。なければ None"""
    w = t.root.create_window(0, 0, 1, 1, 0, X.CopyFromParent)
    atom = t.d.intern_atom
    w.convert_selection(atom("CLIPBOARD"), atom("UTF8_STRING"), atom("GOT"), X.CurrentTime)
    got = []
    def arrived():
        while t.d.pending_events():
            e = t.d.next_event()
            if e.type == X.SelectionNotify and e.requestor == w:
                got.append(e.property)
        return got
    wait(arrived, "クリップボードの返事がない")
    p = w.get_full_property(atom("GOT"), X.AnyPropertyType) if got[0] else None
    w.destroy()
    return bytes(p.value).decode() if p else None


def own_clipboard(t, data, kind="UTF8_STRING", more=(), quiet=False):
    """クリップボードに data を置く。別のプロセスで動かす"""
    code = f"""
import sys
from Xlib import X, display, Xatom
from Xlib.protocol import event
d = display.Display()
w = d.screen().root.create_window(0, 0, 1, 1, 0, X.CopyFromParent)
a = d.intern_atom
w.set_selection_owner(a("CLIPBOARD"), X.CurrentTime)
d.sync()
print("ok", flush=True)
while True:
    e = d.next_event()
    if e.type == X.SelectionClear:
        break
    if e.type != X.SelectionRequest:
        continue
    prop = e.property
    if {quiet!r} and e.target == a("TIMESTAMP"):
        continue
    if e.target == a("TARGETS"):
        e.requestor.change_property(prop, Xatom.ATOM, 32, [a("TARGETS"), a({kind!r}), *{more!r}])
    elif e.target == a({kind!r}):
        e.requestor.change_property(prop, a({kind!r}), 8, {data!r})
    else:
        prop = X.NONE
    e.requestor.send_event(event.SelectionNotify(time=e.time, requestor=e.requestor, selection=e.selection,
                                                 target=e.target, property=prop))
    d.flush()
"""
    p = subprocess.Popen([sys.executable, "-c", code], env=t.env(), stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
    t.procs.append(p)
    eq(p.stdout.readline(), b"ok\n")
    return p


@test()
def clipboard_drains_incr(t):
    """分けて送られてきた中身が大きすぎても、最後まで受け取る。途中でやめると、送る側が待ち続ける"""
    code = """
from Xlib import X, display, Xatom
from Xlib.protocol import event
d = display.Display()
a = d.intern_atom
w = d.screen().root.create_window(0, 0, 1, 1, 0, X.CopyFromParent)
w.set_selection_owner(a("CLIPBOARD"), X.CurrentTime)
d.sync()
print("ok", flush=True)
text, left, to = a("UTF8_STRING"), -1, None
while True:
    e = d.next_event()
    if e.type == X.SelectionRequest:
        if e.target == a("TARGETS"):
            e.requestor.change_property(e.property, Xatom.ATOM, 32, [a("TARGETS"), text])
        elif e.target == text and left < 0:
            to, left = (e.requestor.id, e.property), 30
            e.requestor.change_attributes(event_mask=X.PropertyChangeMask)
            e.requestor.change_property(e.property, a("INCR"), 32, [30 * 65536])
        else:
            e.property = X.NONE
        e.requestor.send_event(event.SelectionNotify(time=e.time, requestor=e.requestor, selection=e.selection,
                                                     target=e.target, property=e.property))
    elif e.type == X.PropertyNotify and e.state == X.PropertyDelete and to == (e.window.id, e.atom):
        if left:
            left -= 1
            e.window.change_property(e.atom, text, 8, b"x" * 65536 if left else b"")
            if not left:
                print("sent", flush=True)
    d.flush()
"""
    p = subprocess.Popen([sys.executable, "-c", code], env=t.env(), stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
    t.procs.append(p)
    eq(p.stdout.readline(), b"ok\n")
    open_app(t, "clipboard")
    assert select.select([p.stdout], [], [], 8)[0], "最後まで受け取らない"
    eq(p.stdout.readline(), b"sent\n")


@test()
def clipboard_mixed_incr(t):
    """分けて送られてきた中身の種類が途中で変われば、受け取らない。終わりを知らせる空のものだけなら、種類が違ってもよい"""
    code = """
import sys
from Xlib import X, display, Xatom
from Xlib.protocol import event
d = display.Display()
a = d.intern_atom
w = d.screen().root.create_window(0, 0, 1, 1, 0, X.CopyFromParent)
w.set_selection_owner(a("CLIPBOARD"), X.CurrentTime)
d.sync()
print("ok", flush=True)
text, raw, parts, to = a("UTF8_STRING"), a("RAW"), [], None
while True:
    e = d.next_event()
    if e.type == X.SelectionRequest:
        if e.target == text:
            parts = ([(text, b"12"), (raw, b"34"), (text, b"")] if sys.argv[1] == "mixed" else [(text, b"12"), (raw, b"")]
                     if sys.argv[1] == "plain" else [(text, b"12")])
            to = e.requestor.id, e.property
            e.requestor.change_attributes(event_mask=X.PropertyChangeMask)
            e.requestor.change_property(e.property, a("INCR"), 32, [4])
        else:
            e.property = X.NONE
        e.requestor.send_event(event.SelectionNotify(time=e.time, requestor=e.requestor, selection=e.selection,
                                                     target=e.target, property=e.property))
    elif e.type == X.PropertyNotify and e.state == X.PropertyDelete and to == (e.window.id, e.atom) and parts:
        kind, data = parts.pop(0)
        e.window.change_property(e.atom, kind, 8, data)
    d.flush()
"""
    open_app(t, "calc")
    for how, want in (("mixed", b"0"), ("plain", b"12")):
        p = subprocess.Popen([sys.executable, "-c", code, how], env=t.env(), stdout=subprocess.PIPE)
        t.procs.append(p)
        eq(p.stdout.readline(), b"ok\n")
        t.key("Control_L", "v")
        t.settle(1)
        t.key("Control_L", "c")
        t.settle(0.3)
        eq((how, clipboard(t).encode()), (how, want))
        p.kill()
    p = subprocess.Popen([sys.executable, "-c", code, "stalled"], env=t.env(), stdout=subprocess.PIPE)   # 途中で止まる
    t.procs.append(p)
    eq(p.stdout.readline(), b"ok\n")
    t.run(t.wm_path, "-scale", "1", "-app", "clipboard")
    wait(lambda: app_window(t, "clipboard"), "開かない")
    t.settle(0.5)
    began = time.time()
    t.key("Escape")                                     # 5 秒待つ間も閉じられる
    wait(lambda: not app_window(t, "clipboard"), "閉じない")
    assert time.time() - began < 2, "すぐに閉じない"


@test()
def calc_app(t):
    """電卓: 計算の結果を、クリップボードに写して確かめる"""
    win = open_app(t, "calc")
    x, y, w, h = t.frame(win)
    eq((w, h), (145, 149))
    t.check(x, y, [(K, 0, 0, 143, 0), (W, 1, 1, 141, 1), (D, 2, 2, 140, 2), (K, 3, 3, 140, 3), (K, 143, 1, 143, 148),
                   (K, 144, 3, 144, 148), (K, 3, 148, 144, 148), (K, 6, 6, 137, 6), (W, 7, 7, 136, 8), (D, 137, 7, 137, 35),
                   (W, 138, 7, 138, 36), (W, 56, 61, 74, 61), (K, 75, 62, 75, 80), (K, 57, 80, 75, 80)])
    names = {"/": "slash", ".": "period", "-": "minus", "=": "Return", "e": "e"}

    def calc(keys):
        for k in keys:
            if k in "+*":
                t.key("Shift_L", {"+": "plus", "*": "asterisk"}[k])
            else:
                t.key(names.get(k, k))
        t.key("Control_L", "c")
        t.settle(0.1)
        return clipboard(t)
    for keys, want in (("12", "12"), ("7/3=", "2.3333333333333"), ("2+3*4=", "20"), ("8-+2=", "10"), ("5-8=", "-3"),
                       (".1+.2=", "0.3"), ("1/3=", "0.3333333333333"),
                       ("12345678.901234-12345678.901233=", "0.000001"), ("1/3*3=", "0.9999999999999"),
                       ("20000000000001/2=", "10000000000001"), ("1/16384=", "0.0000610351563"), ("0-1/16384=", "-0.0000610351563"),
                       (".1+.2-.3*9999999999999*9999999999999*9999999999=", "0"), ("007", "7"), ("1.50", "1.50"),
                       ("99999999999999", "99999999999999"), ("123456789012345", "12345678901234"),
                       ("2*3=4", "4"), ("2*3=+1=", "7")):
        t.key("Escape")
        eq((keys, calc(keys)), (keys, want))
    t.key("Escape")
    eq(calc("255h"), "FF")
    eq(calc("+1="), "100")
    eq(calc("h"), "256")
    t.key("Escape")
    eq(calc("0-1=h"), "FFFFFFFF")                       # 負の数は 2 の補数
    eq(calc("h"), "4294967295")
    t.key("Escape")
    before = calc("5")
    calc("/0=")                                         # ERROR は写さない。C を押すまで、数を受け付けない
    eq((clipboard(t), calc("7")), (before, before))
    t.key("Escape")
    calc("42")
    t.key("Escape")
    t.key("Control_L", "v")
    t.settle(0.2)
    eq(calc("+1="), "43")
    for keys, want in (("2+", "45"), ("5*2+", "53")):   # 貼った数も、入力した数として計算に使う
        t.key("Escape")
        calc("43")
        t.key("Escape")
        for k in keys[:-1]:
            t.key("Shift_L", "asterisk") if k == "*" else t.key(k)
        t.key("Shift_L", "plus")
        t.key("Control_L", "v")
        t.settle(0.2)
        t.key("Shift_L", "asterisk")
        t.key("1")
        eq((keys, calc("=")), (keys, want))
    t.key("Escape")
    eq(calc("8+a-2="), "6")                             # 10 進では A を受け付けない
    t.key("Escape")
    eq(calc("99999999999999+.6="), "6")                 # 丸めて 15 桁になるので ERROR。写さない
    t.key("Escape")
    calc("0-5=")
    t.key("Escape")
    t.key("h")
    t.key("Control_L", "v")
    t.settle(0.2)
    eq(calc(""), "FFFFFFFB")
    t.key("Escape")
    calc("ffffffff")
    t.click(x + 106, y + 51)                            # ±
    eq(calc(""), "1")
    eq(calc("+ffffffff="), "0")                         # 32 ビットを超えた分は捨てる
    eq(calc("ffffffff/2="), "7FFFFFFF")
    eq(calc("ffffffff*ffffffff="), "1")
    eq(calc("0-1=+hh1="), "0")                          # 演算の途中で切り替えても、表示どおりに計算する
    eq(calc("0-1=+h1="), "4294967296")
    t.key("Escape")
    eq(calc("5000000000-5000000000=h"), "0")
    t.key("h")
    t.key("Escape")
    eq(calc("4294967295.9h"), "FFFFFFFF")               # 小数を切り捨ててから、収まるかどうかを見る
    t.key("h")
    t.key("Escape")
    eq(calc("1/3*3=h"), "0")
    t.key("h")
    t.key("Escape")
    eq(calc(".3/.1=h"), "3")                            # 表示しているとおりの数を 16 進にする
    t.key("h")
    t.key("Escape")
    own_clipboard(t, b"3")
    t.key("2")
    t.key("Shift_L", "plus")
    ctrl, v, enter = (t.d.keysym_to_keycode(XK.string_to_keysym(k)) for k in ("Control_L", "v", "Return"))
    for kind, code in ((X.KeyPress, ctrl), (X.KeyPress, v), (X.KeyRelease, v), (X.KeyRelease, ctrl),
                       (X.KeyPress, enter), (X.KeyRelease, enter)):     # 貼った後に続けて打っても、順に処理する
        xtest.fake_input(t.d, kind, code)
    t.d.sync()
    t.settle(0.3)
    eq(calc(""), "5")
    t.key("Escape")
    own_clipboard(t, b"1,234")
    t.key("7")
    t.key("Control_L", "v")
    eq(calc("+1="), "8")
    t.key("Escape")
    own_clipboard(t, b"12\0abc")
    t.key("7")
    t.key("Control_L", "v")
    eq(calc("+1="), "8")
    t.key("Escape")
    own_clipboard(t, b"information")                    # 数でない文は貼らない
    t.key("7")
    t.key("Control_L", "v")
    t.settle(0.2)
    eq(calc("+1="), "8")
    atom = t.d.intern_atom                              # いくつかの種類を 1 度に求める
    req = t.root.create_window(0, 0, 1, 1, 0, X.CopyFromParent)
    req.change_property(atom("PAIRS"), atom("ATOM_PAIR"), 32,
                        [atom("UTF8_STRING"), atom("A1"), atom("image/png"), atom("A2")])
    req.convert_selection(atom("CLIPBOARD"), atom("MULTIPLE"), atom("PAIRS"), X.CurrentTime)
    wait(lambda: req.get_full_property(atom("A1"), X.AnyPropertyType), "MULTIPLE に応えない")
    t.settle(0.1)
    eq(bytes(req.get_full_property(atom("A1"), X.AnyPropertyType).value), b"8")
    eq(list(req.get_full_property(atom("PAIRS"), X.AnyPropertyType).value)[2:], [X.NONE, X.NONE])
    for kx, ky in ((66, 71), (126, 111), (66, 71), (106, 51), (126, 131)):     # 7 + 7 ± =
        t.click(x + kx, y + ky)
    eq(calc(""), "0")
    t.move(x + 66, y + 71)                              # キーの外で離すと、押したことにならない
    t.press()
    t.move(x + 66, y + 140)
    t.release()
    eq(calc(""), "0")
    t.click(x + 17, y + 48)                             # OFF
    wait(lambda: not app_window(t, "calc"), "OFF で閉じない")


@test()
def calc_comma_locale(t):
    """小数点がコンマのロケールでも、同じように計算する"""
    with tempfile.TemporaryDirectory() as tmp:
        subprocess.run(["localedef", "-i", "de_DE", "-f", "UTF-8", tmp + "/de_DE.UTF-8"], check=True, capture_output=True)
        t.env = lambda env=t.env(): dict(env, LOCPATH=tmp, LC_ALL="de_DE.UTF-8")
        open_app(t, "calc")
        for k in ("1", "period", "5"):
            t.key(k)
        t.key("Shift_L", "plus")
        t.key("1")
        t.key("Return")
        t.key("Control_L", "c")
        t.settle(0.1)
        eq(clipboard(t), "2.5")


@test(1, 2)
def meminfo_app(t):
    t.press_menu(22, 15, LOGO["メモリ情報"])
    wait(lambda: app_window(t, "meminfo"), "メモリ情報が開かない")
    t.settle(0.3)
    x, y, w, h = t.frame(app_window(t, "meminfo"))
    eq((w, h), (226 * t.s, 112 * t.s))
    t.move(0, 0)
    t.grab()
    for row in range(3):                                # 名前と値が 3 行ある
        for left, right in ((20, 100), (100, 168)):
            assert any(t.px(x + i * t.s, y + (22 + 16 + 20 * row + j) * t.s) == K
                       for i in range(left, right) for j in range(12)), f"{row + 1} 行目に文字がない"


@test(1, 2)
def chars_app(t):
    s = t.s
    t.press_menu(22, 45, MACHINE["文字選択"])
    wait(lambda: app_window(t, "chars"), "文字選択が開かない")
    t.settle(0.4)
    x, y, w, h = t.frame(app_window(t, "chars"))
    eq((w, h), (396 * s, 222 * s))
    x, y = x + s, y + 22 * s
    t.move(0, 0)
    t.check(x, y, [(K, 12, 5, 380, 5), (W, 13, 126, 381, 126), (W, 26, 11, 29, 119), (K, 62, 10, 353, 10),
                   (W, 64, 12, 80, 12), (K, 81, 13, 81, 28), (K, 83, 29, 99, 29), (W, 358, 10, 358, 120),
                   (K, 374, 12, 375, 122), (W, 12, 150, 381, 160), (W, 334, 179, 374, 179), (K, 375, 180, 375, 196)])

    def cell(row, col):
        t.click(x + (64 + 18 * col + 9) * s, y + (12 + 18 * row + 9) * s)

    def send():
        t.click(x + 350 * s, y + 187 * s)
        t.settle(0.1)
        return clipboard(t)
    cell(4, 0)                                          # 8180 は ÷
    cell(4, 7)
    cell(3, 15)                                         # 817F は文字がない
    eq(send(), "÷∞")
    t.key("BackSpace")
    t.key("a")
    eq(send(), "÷a")
    t.click(x + 366 * s, y + (10 + 36) * s)             # 1 行進む
    cell(4, 1)
    eq(send(), "÷a¢")
    t.click(x + 366 * s, y + (10 + 105) * s)            # 1 画面進む
    t.key("Page_Up")
    t.drag(x + 366 * s, y + 20 * s, x + 366 * s, y + 190 * s)       # 最後まで進む
    cell(5, 1)
    eq(send(), "÷a¢" + bytes((0xEA, 0xA1)).decode("shift_jis"))
    t.drag(x + 366 * s, y + 110 * s, x + 366 * s, y - 50 * s)       # 先頭まで戻る
    cell(2, 1)
    eq(send()[-1], "A")
    n = len(send())
    t.drag(x + 366 * s, y + 20 * s, x + 366 * s, y + 190 * s)
    t.key("space")                                      # 選んだ文字が見えていなければ、入れずに見えるところへ戻す
    eq(len(send()), n)
    t.key("space")
    eq(send()[n - 1:], "AA")
    t.key("Escape")
    wait(lambda: not app_window(t, "chars"), "Esc で閉じない")


@test(1, 2)
def clipboard_app(t):
    s = t.s
    t.press_menu(22, 15, LOGO["クリップボード"])
    wait(lambda: app_window(t, "clipboard"), "クリップボードが開かない")
    win = app_window(t, "clipboard")
    t.settle(0.4)
    x, y, w, h = t.frame(win)
    eq((w, h), (258 * s, (143 + 22 + 19) * s))
    x, y = x + s, y + 22 * s

    def lines():
        """中身を描いた行の番号"""
        t.move(0, 0)
        t.settle(1.3)
        t.grab()
        return [i for i in range(7) if any(t.px(x + a * s, y + (37 + 14 * i + b) * s) == K
                                           for a in range(4, 230) for b in range(12))]

    def shows(want):
        """返事が 1 秒より遅れると、次に尋ねるのは 5 秒後になるので、違っていれば見直す"""
        for _ in range(6):
            if lines() == want: return
        eq(lines(), want)
    shows([])                                           # 空のときの文は、薄い色で描く
    t.check(x, y, [(K, 22, 20, 52, 20), (D, 24, 22, 51, 26), (K, 98, 20, 101, 21), (W, 0, 31, 255, 31),
                   (K, 0, 32, 255, 32), (W, 238, 34, 253, 34), (K, 254, 36, 255, 142)])
    own_clipboard(t, "一\n\n三".encode())
    shows([0, 2])
    own_clipboard(t, b"x" * 38 + b"yy")                 # 1 行に入るのは 37 文字
    shows([0, 1])
    t.click(x + 180 * s, y + 24 * s)                    # 16 進表示。40 バイトは 5 行
    shows([0, 1, 2, 3, 4])
    t.click(x + 36 * s, y + 24 * s)                     # リスト表示。TARGETS と UTF8_STRING
    shows([0, 1])
    own_clipboard(t, b"abc", more=(0x1ffffff0, 0, 0x1ffffff1))  # 正しくないアトムが混ざっても、ほかの名前は出す
    time.sleep(1.2)
    shows([0, 1])
    t.key("Tab")                                        # 内容表示
    own_clipboard(t, b"\x89PNG", "image/png")
    shows([])
    own_clipboard(t, b"caf\xe9", "STRING")               # UTF8_STRING を渡せない持ち主
    shows([0])
    own_clipboard(t, b"a\n\nb", quiet=True)             # TIMESTAMP に返事をしない持ち主
    shows([0, 2])
    p = own_clipboard(t, b"abc")
    shows([0])
    p.send_signal(signal.SIGSTOP)                       # 持ち主が返事をしなければ、そのことを出す
    t.key("Tab")
    time.sleep(1.2)
    shows([])
    t.key("Tab")
    p.send_signal(signal.SIGCONT)
    t.key("Tab")
    own_clipboard(t, b"\n" * 30 + b"z")
    shows([])
    t.key("End")
    shows([6])
    win.configure(width=400 * s, height=250 * s)        # 大きくすると、入る分だけ戻る
    t.settle(0.4)
    x, y, w, h = t.frame(win)
    eq((w, h), (402 * s, (250 + 41) * s))
    x, y = x + s, y + 22 * s
    t.check(x, y, [(W, 382, 34, 397, 34), (K, 398, 36, 399, 249)])
    shows([])
    win.configure(width=10, height=10)                  # 小さくしすぎない
    t.settle(0.4)
    eq(t.frame(win)[2:], (252 * s, (110 + 41) * s))


def client_list(t):
    return root_prop(t, "_NET_CLIENT_LIST") or []


def client_windows(t):
    return [t.d.create_resource_object("window", w) for w in client_list(t)]


def state_home(t, tmp):
    """登録した画面を tmp に置くようにして、WM を起動し直す"""
    t.wm.send_signal(signal.SIGTERM)
    t.wm.wait(10)
    t.wm_env = dict(t.env(), XDG_STATE_HOME=tmp)
    t.start_wm()


def stop_wm(t):
    t.wm.send_signal(signal.SIGTERM)
    t.wm.wait(10)


def screen_command(cwd, *args, each=False):
    """登録するときと同じ書き方のコマンド"""
    q = lambda s: "'" + str(s).replace("'", "'\\''") + "'"
    args = [shutil.which(args[0]), *args[1:]]
    return f"cd {q(cwd)} 2>/dev/null && " + "export SXW_EACH=$$ && " * each + "exec " + " ".join(map(q, args))


def shell_file(path, code):
    with open(path, "w") as f:
        f.write(code + "\n")
    return path


def stop_in(tmp):
    """作業フォルダが tmp のプロセスだけを終わらせる"""
    for pid in filter(str.isdigit, os.listdir("/proc")):
        try:
            if os.readlink(f"/proc/{pid}/cwd") == os.path.realpath(tmp):
                os.kill(int(pid), signal.SIGTERM)
        except OSError:                                 # 終わったか、ほかの利用者のもの
            pass


def saved_screen(tmp):
    try:
        with open(tmp + "/s-x-window/screen") as f:
            return [line.rstrip("\n").split("\t") for line in f]
    except FileNotFoundError:
        return None


@test(1, 2)
def start_screen_dialog(t):
    """スタート画面設定: 寸法、取消、終了時の登録、いまの画面の登録"""
    s = t.s
    with tempfile.TemporaryDirectory() as tmp:
        state_home(t, tmp)
        settings = tmp + "/s-x-window/settings"

        def dialog():
            t.move(700 * s, 400 * s)
            t.press(3)
            t.move(720 * s, (400 + 42) * s)
            t.settle(0.1)
            t.release(3)
            wait(lambda: app_window(t, "startscreen"), "スタート画面設定が開かない")
            t.settle(0.4)
            x, y, w, h = t.frame(app_window(t, "startscreen"))
            eq((w, h), (235 * s, 94 * s))
            return x + 5 * s, y + 23 * s

        def closed():
            wait(lambda: not app_window(t, "startscreen"), "閉じない")
        x, y = dialog()
        t.move(0, 0)
        t.check(x, y, [(K, 143, 20, 173, 20), (D, 145, 22, 172, 26), (K, 186, 20, 189, 21), (W, 145, 48, 174, 48),
                       (K, 146, 65, 175, 65), (W, 16, 48, 114, 48)])
        win = app_window(t, "startscreen")              # ほかのアプリが送ったキーは受け取らない
        for kind in (event.KeyPress, event.KeyRelease):
            win.send_event(kind(time=X.CurrentTime, root=t.root, window=win, child=X.NONE, root_x=0, root_y=0, event_x=5,
                                event_y=5, state=0, same_screen=1, detail=t.d.keysym_to_keycode(XK.XK_Return)))
        t.settle(0.3)
        assert app_window(t, "startscreen") and not os.path.exists(settings), "送られたキーで保存した"
        t.click(x + 158 * s, y + 24 * s)                # する
        t.click(x + 200 * s, y + 57 * s)                # 取消
        closed()
        assert not os.path.exists(settings), "取消なのに保存した"
        x, y = dialog()
        t.click(x + 158 * s, y + 24 * s)
        t.click(x + 160 * s, y + 57 * s)                # 設定
        closed()
        with open(settings) as f:
            eq(f.read(), "always 0\nat-exit 1\n")
        open_app(t, "clock")
        x, y = dialog()
        t.check(x, y, [(K, 143, 20, 146, 21), (D, 188, 22, 215, 26)])
        t.click(x + 60 * s, y + 57 * s)                 # 現在の画面を登録。ダイアログ自身は含まない
        closed()
        wait(lambda: saved_screen(tmp), "登録しない")
        eq([r[1:] for r in saved_screen(tmp)], [["clock", "S-x-window", "exec \"$SXW_SELF\" '-app' 'clock'"]])
        with open(settings, "w") as f:                  # 開いた後で、もう一方の設定が変わっても戻さない
            f.write("always 0\nat-exit 0\n")
        x, y = dialog()
        with open(settings, "w") as f:
            f.write("always 1\nat-exit 0\n")
        t.click(x + 158 * s, y + 24 * s)
        t.click(x + 160 * s, y + 57 * s)
        closed()
        with open(settings) as f:
            eq(f.read(), "always 1\nat-exit 1\n")
        with open(settings, "w") as f:
            f.write("always 0\nat-exit 0\n")
        os.remove(tmp + "/s-x-window/screen")
        os.mkdir(tmp + "/s-x-window/screen")
        x, y = dialog()                                 # 書けなければ、閉じずに知らせる
        t.click(x + 60 * s, y + 57 * s)
        t.settle(0.5)
        assert app_window(t, "startscreen"), "登録できなかったのに閉じた"
        t.key("Escape")
        closed()
        stop_wm(t)
        t.start_wm()                                    # 標準エラー出力に書いたエラーを捨てる


@test()
def session_restore(t):
    """終了したときの画面を、次に起動したときに開き直す"""
    with tempfile.TemporaryDirectory() as tmp:
        os.mkdir(tmp + "/s-x-window")
        with open(tmp + "/s-x-window/settings", "w") as f:
            f.write("at-exit 1\n")
        state_home(t, tmp)
        open_app(t, "calc")
        open_app(t, "clipboard")
        t.run("xterm", "-geometry", "30x5+300+200", "-T", "it's", "-e", "sleep 100")
        t.run("xclock", "-geometry", "100x100+500+50")
        wait(lambda: len(client_list(t)) == 4, "開かない")
        t.settle(0.5)
        calc, clip = app_window(t, "calc"), app_window(t, "clipboard")
        change_state(t, clip, 1, *MAX)
        x, y, _, _ = t.frame(calc)
        t.drag(x + 4, y + 100, x + 4 + 333, y + 100 + 77)
        before = {t.frame(w) for w in client_windows(t)}
        stop_wm(t)
        rows = saved_screen(tmp)
        eq(sorted(r[1] for r in rows), ["calc", "clipboard", "xclock", "xterm"])
        assert "'it'\\''s'" in [r[3] for r in rows if r[1] == "xterm"][0], rows
        for p in t.procs:
            p.terminate()
        wait(lambda: not app_window(t, "calc"), "消えない")
        t.settle(0.3)
        t.start_wm()
        wait(lambda: len(client_list(t)) == 4, "開き直さない")
        t.settle(0.8)
        eq({t.frame(w) for w in client_windows(t)}, before)
        clip = app_window(t, "clipboard")
        change_state(t, clip, 0, *MAX)
        eq(t.frame(clip)[2:], (258, 184))
        for w in client_windows(t):
            w.kill_client()
        t.d.sync()
        wait(lambda: not client_list(t), "閉じない")
        open_app(t, "calc")                             # 後から開いたものは、ふつうの位置に開く
        assert t.frame(app_window(t, "calc"))[:2] != (x + 333, y + 77)


@test()
def session_real_command(t):
    """登録するのは、X サーバーが知っているプロセスのコマンド。アプリが書いた WM_COMMAND と _NET_WM_PID は使わない"""
    with tempfile.TemporaryDirectory() as tmp:
        os.mkdir(tmp + "/s-x-window")
        with open(tmp + "/s-x-window/settings", "w") as f:
            f.write("at-exit 1\n")
        with open(tmp + "/s-x-window/screen", "w") as f:    # 開かないままのアプリ
            true = screen_command(tmp, "true")
            f.write(f"1 2 30 40 0 7\tgone\tGone\t{true}\n5 6 30 40 0 -7\tother\tGone\t{true}\n1 2 30 40 0 7\tgone\tGone\t\n")
        state_home(t, tmp)
        code = ("import sys, time; from Xlib import X, Xatom, display; d = display.Display(); "
                "w = d.screen().root.create_window(0, 0, 80, 50, 0, X.CopyFromParent); w.set_wm_class('forged', 'Forged'); "
                "w.change_property(d.intern_atom('WM_COMMAND'), Xatom.STRING, 8, b'evil\\0'); "
                "w.change_property(d.intern_atom('_NET_WM_PID'), Xatom.CARDINAL, 32, [int(sys.argv[1])]); "
                "w.map(); d.sync(); time.sleep(100)")
        with open(tmp + "/forged.py", "w") as f:
            f.write(code)
        args = ["python3", tmp + "/forged.py", str(t.wm.pid)]
        t.procs.append(subprocess.Popen(args, env=t.env()))
        wait(lambda: len(client_list(t)) == 1, "開かない")
        far = t.window(100, 60, "far")
        far.set_wm_class("far", "Far")
        far.change_property(t.d.intern_atom("WM_CLIENT_MACHINE"), Xatom.STRING, 8, b"another-host")    # ssh -X で開いたもの
        t.d.sync()
        stop_wm(t)
        forged, *gone = saved_screen(tmp)                       # 待っている間は残す。番号は重ならない
        eq([r[1:] for r in gone], [["gone", "Gone", true], ["other", "Gone", true], ["gone", "Gone", ""]])
        a, b, c = (int(r[0].split()[5]) for r in gone)
        assert a == c and a < 0 and b < 0 and a != b, (a, b, c)
        eq(forged[1:3], ["forged", "Forged"])
        eq(shlex.split(forged[3]), ["cd", os.getcwd(), "2>/dev/null", "&&", "exec", shutil.which("python3"), *args[1:]])


@test()
def session_same_class(t):
    """同じ種類のウィンドウが、登録と違う順で開いても取り違えない。もう開いているものは、開かない"""
    with tempfile.TemporaryDirectory() as tmp:
        os.mkdir(tmp + "/s-x-window")
        def rows(*rows):
            with open(tmp + "/s-x-window/screen", "w") as f:
                f.writelines("\t".join(r) + "\n" for r in rows)
        def positions():
            return sorted(t.frame(w)[:2] for w in client_windows(t))
        late = screen_command(tmp, "sh", shell_file(tmp + "/late.sh", "sleep 1.5; exec xclock -geometry 60x60"))
        rows(("50 60 100 100 0 0", "xclock", "XClock", late),
             ("300 200 120 120 0 0", "xclock", "XClock", screen_command(tmp, "xclock")))
        state_home(t, tmp)
        wait(lambda: len(client_list(t)) == 1, "開かない")
        t.settle(0.3)
        eq(positions(), [(300, 200)])
        wait(lambda: len(client_list(t)) == 2, "開かない")
        t.settle(0.3)
        eq(positions(), [(50, 60), (300, 200)])
        t.wm.kill()                                     # 異常終了。ウィンドウは残る
        t.wm.wait()
        t.settle(0.3)
        rows(("50 60 100 100 0 0", "xclock", "XClock", screen_command(tmp, "xclock", "-geometry", "60x60")),
             ("300 200 120 120 0 0", "xclock", "XClock", screen_command(tmp, "xclock")),
             ("400 50 145 149 0 0", "calc", "S-x-window", 'exec "$SXW_SELF" -app calc'))
        t.start_wm()
        wait(lambda: len(client_list(t)) == 3, "開かない")
        t.settle(0.8)
        eq((len(client_list(t)), t.frame(app_window(t, "calc"))[:2]), (3, (400, 50)))


@test()
def session_two_windows_each(t):
    """2 つのウィンドウを開くプロセスが 2 つあり、登録と違う順で開いても、位置を取り違えない。プロセスの中の順も問わない"""
    code = """
import sys, time
from Xlib import X, display
d = display.Display()
time.sleep(float(sys.argv[1]))
for i in (1, 0):
    w = d.screen().root.create_window(0, 0, 80, 50, 0, X.CopyFromParent)
    w.set_wm_class("two" + str(i), "Two")
    w.set_wm_name(sys.argv[2] + str(i))
    w.map()
    d.sync()
    time.sleep(0.2)
time.sleep(100)
"""
    with tempfile.TemporaryDirectory() as tmp:
        os.mkdir(tmp + "/s-x-window")
        with open(tmp + "/two.py", "w") as f:
            f.write(code)
        with open(tmp + "/s-x-window/screen", "w") as f:
            for n, (name, delay) in enumerate((("a", 1.5), ("b", 0))):
                for i in range(2):
                    cmd = screen_command(tmp, sys.executable, "two.py", delay, name) if not i else ""
                    f.write(f"{100 + 200 * i} {100 + 150 * n} 80 50 0 {n + 1}\ttwo{i}\tTwo\t{cmd}\n")
        state_home(t, tmp)
        wait(lambda: len(client_list(t)) == 4, "開かない")
        t.settle(0.5)
        eq({w.get_wm_name(): t.frame(w)[:2] for w in client_windows(t)},
           {"a0": (100, 100), "a1": (300, 100), "b0": (100, 250), "b1": (300, 250)})
        t.wm.kill()                                     # もう開いているウィンドウは、開き直さない
        t.wm.wait()
        t.settle(0.3)
        with open(tmp + "/s-x-window/screen", "w") as f:
            for i in range(2):
                cmd = f"cd '{tmp}' 2>/dev/null && exec '{sys.executable}' 'two.py' '1.5' 'a'" if not i else ""
                f.write(f"100 100 80 50 0 1\ttwo{i}\tTwo\t{cmd}\n")
        t.start_wm()
        t.settle(2.5)
        eq(len(client_list(t)), 4)
        for w in client_windows(t):
            if w.get_wm_name()[0] == "b":
                w.kill_client()
                break
        t.settle(0.4)
        t.wm.kill()                                     # WM_CLASS が変わったものが 1 つだけ残っていれば、もう 1 つだけを開く
        t.wm.wait()
        t.settle(0.3)
        with open(tmp + "/s-x-window/screen", "w") as f:
            for n in (1, 2):
                for i in range(2):
                    cmd = screen_command(tmp, sys.executable, "two.py", 1.5, "a") if not i else ""
                    f.write(f"100 100 80 50 0 {n}\told{i}\tTwo\t{cmd}\n")
        t.start_wm()
        t.settle(3)
        eq(sorted(w.get_wm_name() for w in client_windows(t)), ["a0", "a0", "a1", "a1"])


@test()
def session_packaged(t):
    """snap のアプリは snap run で、D-Bus から起動されたアプリは --gapplication-service を除いて登録する"""
    if os.geteuid() or os.path.exists("/snap"):         # Docker の中だけで確かめる
        return
    code = """
import sys, time
from Xlib import X, display
d = display.Display()
w = d.screen().root.create_window(0, 0, 80, 50, 0, X.CopyFromParent)
w.set_wm_class(sys.argv[1], "App")
w.map()
d.sync()
time.sleep(100)
"""
    with tempfile.TemporaryDirectory() as tmp:
        os.mkdir(tmp + "/s-x-window")
        with open(tmp + "/s-x-window/settings", "w") as f:
            f.write("at-exit 1\n")
        state_home(t, tmp)
        try:
            os.makedirs("/snap/web/1")
            shutil.copy(os.path.realpath(sys.executable), "/snap/web/1/python")
            with open(tmp + "/app.py", "w") as f:
                f.write(code)
            for exe, name, env in (("/snap/web/1/python", "good", "web"), ("/snap/web/1/python", "bad", "web;x"),
                                   (sys.executable, "plain", "web")):
                t.procs.append(subprocess.Popen([exe, tmp + "/app.py", name],
                                                env=dict(t.env(), SNAP_INSTANCE_NAME=env, PYTHONHOME=sys.base_prefix)))
            wait(lambda: len(client_list(t)) == 3, "開かない")
            stop_wm(t)
        finally:
            shutil.rmtree("/snap")
        rows = {r[1]: r[3] for r in saved_screen(tmp)}
        eq((sorted(rows), rows["good"]), (["good", "plain"], "exec snap run web"))
        assert rows["plain"].endswith(" 'plain'"), rows


@test()
def session_relative(t):
    """相対パスで実行したアプリは、絶対パスで登録する。作業ディレクトリを変えていて、別のファイルになるなら登録しない"""
    code = """
import os, sys, time
from Xlib import X, display
if sys.argv[1] == "moved":
    os.chdir("/")
d = display.Display()
w = d.screen().root.create_window(0, 0, 80, 50, 0, X.CopyFromParent)
w.set_wm_class(sys.argv[1], "App")
w.map()
d.sync()
time.sleep(100)
"""
    with tempfile.TemporaryDirectory() as tmp:
        os.mkdir(tmp + "/s-x-window")
        with open(tmp + "/s-x-window/settings", "w") as f:
            f.write("at-exit 1\n")
        with open(tmp + "/app.py", "w") as f:
            f.write(code)
        state_home(t, tmp)
        shutil.copy(os.path.realpath(sys.executable), tmp + "/python")
        runnable(tmp + "/python")
        for name in ("stayed", "moved"):
            t.procs.append(subprocess.Popen(["./python", tmp + "/app.py", name], cwd=tmp,
                                            env=dict(t.env(), PYTHONHOME=sys.base_prefix)))
        wait(lambda: len(client_list(t)) == 2, "開かない")
        stop_wm(t)
        rows = saved_screen(tmp)
        eq([(r[1], shlex.split(r[3])[5]) for r in rows], [("stayed", tmp + "/./python")])
        os.remove(tmp + "/s-x-window/screen")
        t.start_wm()                                    # 絶対パスのスクリプトに、相対パスの引数を渡したとき
        for p in t.procs:
            if p.args[0] == "./python":
                p.kill()
        wait(lambda: not client_list(t), "閉じない")
        for name in ("stayed", "moved"):
            t.procs.append(subprocess.Popen([shutil.which("python3"), tmp + "/app.py", name, "docs/data.txt"], cwd=tmp,
                                            env=dict(t.env(), PWD=tmp)))
        wait(lambda: len(client_list(t)) == 2, "開かない")
        stop_wm(t)
        eq([r[1] for r in saved_screen(tmp)], ["stayed"])
        for p in t.procs:
            p.kill()
        t.settle(0.3)
        os.remove(tmp + "/s-x-window/screen")
        t.start_wm()                                    # PATH の違うところで実行したアプリは、実際のファイルで登録する
        os.rename(tmp + "/python", tmp + "/xclock")
        t.procs.append(subprocess.Popen(["xclock", tmp + "/app.py", "path"], cwd="/",
                                        env=dict(t.env(), PYTHONHOME=sys.base_prefix, PATH=tmp + ":/usr/bin:/bin"),
                                        executable=tmp + "/xclock"))
        wait(lambda: len(client_list(t)) == 1, "開かない")
        stop_wm(t)
        eq([(r[1], shlex.split(r[3])[5]) for r in saved_screen(tmp)], [("path", tmp + "/xclock")])
        t.procs[-1].kill()
        t.settle(0.3)
        os.remove(tmp + "/s-x-window/screen")
        t.start_wm()                                    # まだ保存していないファイルを開いているアプリも登録する
        with open(tmp + "/edit.c", "w") as f:
            f.write("""#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <unistd.h>
int main(int n, char **v) {
    Display *d = XOpenDisplay(0);
    Window w = XCreateSimpleWindow(d, DefaultRootWindow(d), 0, 0, 80, 50, 0, 0, 0);
    XSetClassHint(d, w, &(XClassHint){"edit", "Edit"});
    XMapWindow(d, w);
    XFlush(d);
    sleep(100);
    return n + !v;
}
""")
        subprocess.run(["cc", tmp + "/edit.c", "-o", tmp + "/edit", "-lX11"], check=True)
        os.mkdir(tmp + "/docs")
        for arg in (tmp + "/new.txt", "docs/new.txt", "none/new.txt", "'" * 40000, "app.py", "deleted"):  # 「'」が並ぶものは、書くと長すぎる
            at = tmp
            if arg == "deleted":                        # 作業ディレクトリが消え、紛らわしい名前のものがある
                at = tmp + "/gone"
                os.mkdir(at)
            pwd = "/" if arg in ("none/new.txt", "app.py") else at      # 作業ディレクトリを変えたもの
            t.procs.append(subprocess.Popen([tmp + "/edit", arg], cwd=at, env=dict(t.env(), PWD=pwd)))
        os.rmdir(tmp + "/gone")
        os.mkdir(tmp + "/gone (deleted)")
        # 引数に直接書いたプログラムは、何を実行するか調べられないので登録しない
        t.procs.append(subprocess.Popen(["python3", "-c", "import time; from Xlib import X, display; d = display.Display(); "
                                         "w = d.screen().root.create_window(0, 0, 80, 50, 0, X.CopyFromParent); "
                                         "w.set_wm_class('inline', 'Inline'); w.map(); d.sync(); time.sleep(100)  # " + "x" * 300],
                                        env=dict(t.env(), PWD=os.getcwd())))
        for name in ("here", "elsewhere"):              # スクリプトの場所が確かなものだけを登録する
            t.procs.append(subprocess.Popen(["python3", "app.py", name], cwd=tmp,
                                            env=dict(t.env(), PWD=tmp if name == "here" else "/")))
        t.procs.append(subprocess.Popen(["python3", "-mapp", "joined"], cwd=tmp, env=dict(t.env(), PWD="/")))
        os.symlink(os.path.realpath(sys.executable), tmp + "/alias")
        t.procs.append(subprocess.Popen([tmp + "/alias", "app.py", "alias"], cwd=tmp, env=dict(t.env(), PWD="/")))
        wait(lambda: len(client_list(t)) == 11, "開かない")
        stop_wm(t)
        eq(sorted(shlex.split(r[3])[6] for r in saved_screen(tmp)), sorted([tmp + "/new.txt", "docs/new.txt", "app.py"]))


@test()
def session_dbus_app(t):
    """D-Bus から起動されたアプリは、ウィンドウの数だけコマンドを実行し、1 つのプロセスが開いても元の位置に戻す"""
    code = f"""#!{sys.executable}
import os, sys, time
from Xlib import X, display
here = os.path.dirname(os.path.abspath(__file__))
if sys.argv[1:] == ["--gapplication-service"]:
    count = 2
else:
    open(here + "/ran" + str(os.getpid()), "w").close()
    time.sleep(0.3)
    first = min(f for f in os.listdir(here) if f.startswith("ran"))
    count = 2 if first == "ran" + str(os.getpid()) else 0
d = display.Display()
for i in range(count):
    w = d.screen().root.create_window(0, 0, 80, 50, 0, X.CopyFromParent)
    w.set_wm_class("svc", "Svc")
    w.set_wm_normal_hints(flags=1, x=0, y=0)
    w.map()
    d.sync()
    time.sleep(0.3)
time.sleep(100 if count else 0)
"""
    with tempfile.TemporaryDirectory() as tmp:
        os.mkdir(tmp + "/s-x-window")
        with open(tmp + "/s-x-window/settings", "w") as f:
            f.write("at-exit 1\n")
        with open(tmp + "/svc", "w") as f:
            f.write(code)
        os.chmod(tmp + "/svc", 0o755)
        runnable(tmp + "/svc")
        state_home(t, tmp)
        t.run(tmp + "/svc", "--gapplication-service")
        wait(lambda: len(client_list(t)) == 2, "開かない")
        t.settle(0.3)
        a, b = client_windows(t)
        a.configure(x=100, y=100)
        b.configure(x=400, y=250)
        t.settle()
        at = {t.frame(w)[:2] for w in (a, b)}
        stop_wm(t)
        rows = saved_screen(tmp)
        eq((len(rows), "gapplication" in str(rows), rows[0][3]), (2, False, rows[1][3]))
        for p in t.procs:
            p.terminate()
        t.settle(0.5)
        t.start_wm()
        wait(lambda: len(client_list(t)) == 2, "開かない")
        t.settle(0.5)
        eq({t.frame(w)[:2] for w in client_windows(t)}, at)
        stop_wm(t)
        eq(saved_screen(tmp), rows)                     # 開き直したものも、ウィンドウの数だけ登録する
        t.wm_args = ["-config", tmp + "/config"]        # startup に書いてあれば登録しない
        with open(tmp + "/config", "w") as f:
            f.write(f"startup sleep 0; env -u NOTHING nice -n 1 {tmp}/alias\n")
        os.symlink(tmp + "/svc2/svc", tmp + "/alias")   # 別名でも見分ける
        os.mkdir(tmp + "/svc2")
        shutil.copy("/bin/true", tmp + "/svc2/svc")
        os.remove(tmp + "/s-x-window/screen")
        for w in t.root.query_tree().children:
            try:
                if w.get_wm_class() == ("svc", "Svc"):
                    w.kill_client()
                    t.d.sync()
            except error.BadWindow:                     # 1 つ目と一緒に消えた
                pass
        t.run(tmp + "/svc", "--gapplication-service")   # s-x-window より前に開いたので、名前で見分ける
        t.settle(1.5)
        t.start_wm()
        wait(lambda: len(client_list(t)) == 2, "開かない")
        stop_wm(t)
        eq(saved_screen(tmp), [])
        os.makedirs(tmp + "/share/applications")        # ランチャーから起動しても見分ける
        with open(tmp + "/share/applications/org.x.Svc.desktop", "w") as f:
            f.write(f"[Desktop Action new]\nExec=true\n[Desktop Entry]\nName=S\nExec=env A=1 {tmp}/svc %U\n")
        with open(tmp + "/config", "w") as f:
            f.write("startup gio open /nowhere; false && gtk-launch org.x.Svc\n")
        t.wm_env["XDG_DATA_DIRS"] = tmp + "/share"
        t.start_wm()
        wait(lambda: len(client_list(t)) == 2, "開かない")
        stop_wm(t)
        eq(saved_screen(tmp), [])
        with open(tmp + "/config", "w") as f:           # 引数に名前があるだけなら登録する
            f.write("startup true svc\nstartup env X=1 true svc\n")
        t.start_wm()
        wait(lambda: len(client_list(t)) == 2, "開かない")
        stop_wm(t)
        eq(len(saved_screen(tmp)), 2)


@test()
def session_startup_setsid(t):
    """startup から別のセッションで起動したものも登録しない。同じ環境変数を引き継いだほかのアプリは登録する"""
    def body(u, tmp):
        os.mkdir(tmp + "/s-x-window")
        with open(tmp + "/s-x-window/settings", "w") as f:
            f.write("at-exit 1\n")
        stop_wm(u)
        u.wm_env = dict(u.env(), XDG_STATE_HOME=tmp)
        u.start_wm()
        wait(lambda: len(client_list(u)) >= 1, "開かない")
        master, slave = pty.openpty()                   # startup の端末から開いたもの
        u.procs.append(subprocess.Popen(["xterm"], env=dict(u.env(), SXW_FROM_STARTUP="1"), stderr=subprocess.DEVNULL,
                                        start_new_session=True, pass_fds=[slave],
                                        preexec_fn=lambda: fcntl.ioctl(slave, termios.TIOCSCTTY, 0)))
        wait(lambda: any(w.get_wm_class()[0] == "xterm" for w in client_windows(u)), "開かない")
        u.settle(0.3)
        stop_wm(u)
        eq([r[1] for r in saved_screen(tmp)], ["xterm"])
        u.start_wm()                                    # もう開いているので、開き直さない
        u.settle(1.5)
        eq([w.get_wm_class()[0] for w in client_windows(u)].count("xterm"), 1)
        os.close(master)
        os.close(slave)
    for text in ("startup setsid -f xclock\n", "startup sh '@/launch.sh'\n"):
        with_config(text, body, files={"launch.sh": "setsid xclock &\n"})


@test()
def session_startup_dbus(t):
    """startup のランチャーを通して D-Bus から起動されたアプリも登録しない"""
    code = """#!/usr/bin/env python3
import os, sys, time
from Xlib import X, display
while not os.path.exists(os.path.dirname(os.path.abspath(__file__)) + "/go"):
    time.sleep(0.1)
d = display.Display()
w = d.screen().root.create_window(0, 0, 80, 50, 0, X.CopyFromParent)
w.set_wm_class("svc", "Svc")
w.map()
d.sync()
time.sleep(100)
"""
    def body(u, tmp):
        os.mkdir(tmp + "/s-x-window")
        with open(tmp + "/s-x-window/settings", "w") as f:
            f.write("at-exit 1\n")
        stop_wm(u)
        os.remove(tmp + "/go")
        u.wm_env = dict(u.env(), XDG_STATE_HOME=tmp)
        u.procs.append(subprocess.Popen([sys.executable, tmp + "/svc", "--gapplication-service"], env=u.env(),
                                        stderr=subprocess.DEVNULL))
        u.start_wm()
        wait(lambda: len(client_list(u)) == 1, "開かない")
        u.settle(0.3)
        stop_wm(u)
        eq(saved_screen(tmp), [])
        u.start_wm()                                    # 起動し直しても覚えている
        u.settle(0.5)
        stop_wm(u)
        eq(saved_screen(tmp), [])
    with_config("startup touch '@/go'\n", body, files={"svc": code})


@test()
def session_same_class_order(t):
    """同じプロセスが開いた同じ種類のウィンドウは、重なり順が変わっていても、開いた順に登録する。値を取るオプションがあってもよい"""
    code = """import time
from Xlib import X, display
d = display.Display()
made = [d.screen().root.create_window(0, 0, 80, 50, 0, X.CopyFromParent) for i in range(2)]
for i, w in enumerate(reversed(made)):                  # 作った順と、開く順は違う
    w.set_wm_class("a", "A")
    w.set_wm_name(str(i))
    w.map()
    d.sync()
    time.sleep(0.2)
time.sleep(100)
"""
    with tempfile.TemporaryDirectory() as tmp:
        os.mkdir(tmp + "/s-x-window")
        with open(tmp + "/s-x-window/settings", "w") as f:
            f.write("at-exit 1\n")
        with open(tmp + "/app.py", "w") as f:
            f.write(code)
        state_home(t, tmp)
        t.procs.append(subprocess.Popen(["python3", "-W", "ignore", tmp + "/app.py", "x"], env=t.env()))
        wait(lambda: len(client_list(t)) == 2, "開かない")
        t.settle(0.3)

        def places():
            return {w.get_wm_name(): t.frame(w)[:2] for w in client_windows(t)}
        for w in client_windows(t):
            w.configure(x=100 + 300 * int(w.get_wm_name()), y=200)
        t.settle()
        for w in client_windows(t):
            if w.get_wm_name() == "0":                  # 先に開いたほうを前に出す
                x, y, _, _ = t.frame(w)
                t.click(x + 60, y + 8)
        at = places()
        restart = [w.id for w in client_windows(t)]
        t.press_menu(22, 15, LOGO["再起動"])            # 再起動しても、開いた順を覚えている
        time.sleep(0.7)
        t.settle()
        eq([w.id for w in client_windows(t)], restart)
        stop_wm(t)
        eq(len(saved_screen(tmp)), 2)
        for p in t.procs:
            p.terminate()
        t.settle(0.5)
        t.start_wm()
        wait(lambda: len(client_list(t)) == 2, "開かない")
        t.settle(0.5)
        eq(places(), at)


@test()
def session_unmaximized_venv(t):
    """最大化して開くアプリを戻して登録すると、戻した大きさで開く。仮想環境の Python は、そこにあるもので開き直す"""
    code = """import time
from Xlib import X, Xatom, display
d = display.Display()
w = d.screen().root.create_window(0, 0, 200, 100, 0, X.CopyFromParent)
w.set_wm_class("a", "A")
w.change_property(d.intern_atom("_NET_WM_STATE"), Xatom.ATOM, 32,
                  [d.intern_atom("_NET_WM_STATE_MAXIMIZED_VERT"), d.intern_atom("_NET_WM_STATE_MAXIMIZED_HORZ")])
w.map()
d.sync()
time.sleep(100)
"""
    with tempfile.TemporaryDirectory() as tmp:
        os.makedirs(tmp + "/s-x-window")
        os.mkdir(tmp + "/bin")
        os.symlink(shutil.which("python3"), tmp + "/bin/python3")
        with open(tmp + "/s-x-window/settings", "w") as f:
            f.write("at-exit 1\n")
        with open(tmp + "/app.py", "w") as f:
            f.write(code)
        state_home(t, tmp)
        t.procs.append(subprocess.Popen(["python3", tmp + "/app.py"], executable=tmp + "/bin/python3",
                                        env=dict(t.env(), PATH=tmp + "/bin:" + t.env()["PATH"])))
        wait(lambda: len(client_list(t)) == 1, "開かない")
        t.settle(0.3)
        win = client_windows(t)[0]
        assert t.frame(win)[2] > 500
        change_state(t, win, 0, *MAX)
        at = t.frame(win)
        stop_wm(t)
        assert f"exec '{tmp}/bin/python3' " in saved_screen(tmp)[0][3], saved_screen(tmp)
        win.kill_client()
        t.settle(0.3)
        t.start_wm()
        wait(lambda: len(client_list(t)) == 1, "開かない")
        t.settle(0.5)
        eq(t.frame(client_windows(t)[0]), at)


@test()
def session_slow_to_open(t):
    """開くのが遅いアプリを開き直している間に、同じコマンドを自分で実行しても、登録した位置を取られない"""
    code = """import os, sys, time
from Xlib import X, display
slow = not os.path.exists("quick")
if slow and os.path.exists("fork"):                     # 起動したプロセスは終わり、セッションも分ける
    if os.fork():
        sys.exit()
    os.setsid()
time.sleep(2.5 if slow else 0)
d = display.Display()
w = d.screen().root.create_window(0, 0, 80, 50, 0, X.CopyFromParent)
w.set_wm_class("a", "A")
w.set_wm_name("slow" if slow else "quick")
w.map()
d.sync()
time.sleep(100)
"""
    for fork in (False, True):
        with tempfile.TemporaryDirectory() as tmp:
            os.mkdir(tmp + "/s-x-window")
            with open(tmp + "/app.py", "w") as f:
                f.write(code)
            with open(tmp + "/s-x-window/screen", "w") as f:
                f.write(f"400 300 80 50 0 7\ta\tA\tcd '{tmp}' 2>/dev/null && exec '{shutil.which('python3')}' 'app.py'\n")
            if fork:
                open(tmp + "/fork", "w").close()
            state_home(t, tmp)
            time.sleep(1)
            open(tmp + "/quick", "w").close()
            t.procs.append(subprocess.Popen([shutil.which("python3"), "app.py"], cwd=tmp, env=dict(t.env(), PWD=tmp)))
            wait(lambda: len(client_list(t)) == 2, "開かない")
            t.settle(0.3)
            eq({w.get_wm_name(): t.frame(w)[:2] == (400, 300) for w in client_windows(t)}, {"slow": True, "quick": False})
            for w in client_windows(t):
                w.kill_client()
            t.d.sync()
            wait(lambda: not client_list(t), "閉じない")


@test()
def session_shared_place(t):
    """ほかの利用者が書き換えられるところにあるものを実行するアプリは、登録しない"""
    code = """import sys, time
from Xlib import X, display
d = display.Display()
w = d.screen().root.create_window(0, 0, 80, 50, 0, X.CopyFromParent)
w.set_wm_class(sys.argv[1], "A")
w.map()
d.sync()
time.sleep(100)
"""
    python = shutil.which("python3")
    with tempfile.TemporaryDirectory() as tmp, tempfile.TemporaryDirectory(dir="/tmp") as shared:
        os.mkdir(tmp + "/s-x-window")
        state_home(t, tmp)
        for at in (tmp, shared):
            with open(at + "/app.py", "w") as f:
                f.write(code)
            with open(at + "/run", "w") as f:
                f.write("#!/bin/sh\n")
            os.chmod(at + "/run", 0o755)
        os.symlink(shared + "/app.py", tmp + "/link.py")
        os.symlink(shared + "/gone", tmp + "/dangling")
        os.symlink(shared + "/app.py", tmp + "/module.py")
        os.symlink(shared + "/app.py", tmp + "/bytes.pyc")
        os.symlink(shared + "/app.py", tmp + "/-app.py")
        os.mkfifo(shared + "/fifo")
        os.symlink(shared + "/run", tmp + "/linked.sh")
        os.symlink(shared + "/run", tmp + "/linked file")
        shutil.copy(tmp + "/run", tmp + "/own.sh")
        os.mkdir(tmp + "/my share")
        shutil.copy(tmp + "/run", tmp + "/my share")
        os.chmod(tmp + "/my share", 0o777)
        shutil.copy(tmp + "/app.py", tmp + "/-own.py")
        os.mkdir(tmp + "/deep")
        os.symlink(shared + "/app.py", tmp + "/deep/__main__.py")
        os.mkdir(shared + "/pack")
        for at in (shared, tmp):
            open(at + "/a b.txt", "w").close()
        os.symlink(tmp + "/app.py", shared + "/middle")     # リンクの途中だけが、書き換えられるところにある
        os.symlink(shared + "/middle", tmp + "/twice.py")
        os.mkdir(tmp + "/open")
        shutil.copy(tmp + "/app.py", tmp + "/open")
        os.chmod(tmp + "/open", 0o777)
        shutil.copytree(tmp + "/open", tmp + "/team")
        os.chmod(tmp + "/team", 0o775)
        shutil.copytree(tmp + "/open", tmp + "/mine")
        os.chmod(tmp + "/mine", 0o775)
        if not os.getuid():
            os.chown(tmp + "/team", 0, 100)             # 利用者のいるグループ (users)
            subprocess.run(["useradd", "-M", "-g", "100", "sxw-other"], check=False, capture_output=True)
        for args, cwd in (((tmp + "/app.py", "ok"), tmp), ((tmp + "/app.py", "ok4", "sh " + tmp + "/run /dev/null"), tmp),
                          ((tmp + "/app.py", "m", "cd " + shared + " && ./run"), tmp),
                          ((tmp + "/app.py", "v", shared + "/a b.txt"), tmp), ((tmp + "/app.py", "w", "--log=" + shared + "/a b.txt"), tmp),
                          ((tmp + "/app.py", "ok5", "--log=" + tmp + "/a b.txt", tmp + "/a b.txt", "/dev/null"), tmp), ((tmp + "/mine/app.py", "ok3"), tmp),
                          ((tmp + "/team/app.py", "g" if not os.getuid() else "ok6"), tmp),
                          ((tmp + "/app.py", "h", "-e", shared + "/gone"), tmp),
                          ((tmp + "/app.py", "i", "-e", tmp + "/dangling"), tmp),
                          ((tmp + "/twice.py", "j"), tmp), ((tmp + "/app.py", "k", "sh", "gone"), shared),
                          ((tmp + "/app.py", "n", "python3", "-m", "pack"), shared),
                          (("-m", "module", "p"), tmp), (("-m", "deep", "q"), tmp), (("-m", "app", "ok7"), tmp),
                          (("--", "-app.py", "y4"), tmp),
                          ((tmp + "/app.py", "y5", f"sh '{tmp}/my share/run'"), tmp),
                          ((tmp + "/app.py", "y6", f"sh {tmp}/my\\ share/run"), tmp),
                          ((tmp + "/app.py", "y7", "sh $PWD/run"), tmp),
                          ((tmp + "/app.py", "y8", f"sh -c \"sh '{tmp}/my share/run'\""), tmp),
                          ((tmp + "/app.py", "y9", "cd deep && sh run.sh"), tmp), (("--", "-own.py", "ok9"), tmp),
                          ((tmp + "/app.py", "ya", "sh", shared + "/fifo"), tmp), ((tmp + "/app.py", "yb", "sh " + shared + "/fifo"), tmp),
                          ((tmp + "/app.py", "yg", "sh linked.sh"), tmp), ((tmp + "/app.py", "ok93", "sh own.sh"), tmp),
                          ((tmp + "/app.py", "yj", "./run;true"), tmp),
                          ((tmp + "/app.py", "ok94", "mailto:a@example.com?subject=x&body=y"), tmp),
                          ((tmp + "/app.py", "yh", 'sh "linked file"'), tmp), ((tmp + "/app.py", "yi", "sh linked\\ file"), tmp),
                          ((tmp + "/app.py", "yd", "-Iopen"), tmp), ((tmp + "/app.py", "ye", "-Iopen/none"), tmp),
                          ((tmp + "/app.py", "yf", "--lib:open"), tmp), ((tmp + "/app.py", "ok92", "-Ideep"), tmp),
                          ((tmp + "/app.py", "yc", "~/run"), tmp), ((tmp + "/app.py", "ok91", "https://example.com/?a=1&b=~2*"), tmp),
                          ((tmp + "/app.py", "r", "python3 -m module"), tmp), ((tmp + "/app.py", "u", "python3", "-m", "bytes"), tmp), ((tmp + "/app.py", "s", "python3", "-mdeep"), tmp),
                          ((tmp + "/app.py", "o", "python3", shared + "/pack"), tmp),
                          ((tmp + "/app.py", "l", "sh " + shared + "/gone"), tmp), ((shared + "/app.py", "a"), tmp), (("app.py", "b"), shared),
                          ((tmp + "/link.py", "c"), tmp), ((tmp + "/open/app.py", "d"), tmp),
                          ((tmp + "/app.py", "e", shared + "/run"), tmp), ((tmp + "/app.py", "f", "sh", shared + "/app.py"), tmp),
                          ((tmp + "/app.py", "ok2", tmp + "/run", tmp + "/app.py"), tmp),
                          ((tmp + "/app.py", "x", "-jar", shared + "/app.py"), tmp),
                          ((tmp + "/app.py", "y", "-cp", tmp + "/run:" + shared + "/run"), tmp),
                          ((tmp + "/app.py", "z", "-I" + shared), tmp),
                          ((tmp + "/app.py", "ok8", "-cp", tmp + "/run:" + tmp + "/app.py", "-I" + tmp, "https://example.com/tmp/x"), tmp),
                          ((tmp + "/app.py", "y2", "-javaagent:" + shared + "/run"), tmp), ((tmp + "/app.py", "y3", "file://" + shared + "/run"), tmp)):
            t.procs.append(subprocess.Popen([python, *args], cwd=cwd, env=dict(t.env(), PWD=cwd)))
        wait(lambda: len(client_list(t)) == 55, "開かない")
        with open(tmp + "/s-x-window/settings", "w") as f:
            f.write("at-exit 1\n")
        stop_wm(t)
        eq(sorted(row[1] for row in saved_screen(tmp)), ["ok", "ok2", "ok3", "ok4", "ok5"] + ["ok6"] * bool(os.getuid()) + ["ok7", "ok8", "ok9", "ok91", "ok92", "ok93", "ok94"])


@test()
def session_closed_while_opening(t):
    """ウィンドウの 1 つだけを開いて終わったアプリは、残りを待っている間に登録しても、登録に残らない"""
    with tempfile.TemporaryDirectory() as tmp:
        os.mkdir(tmp + "/s-x-window")
        with open(tmp + "/s-x-window/settings", "w") as f:
            f.write("at-exit 1\n")
        with open(tmp + "/s-x-window/screen", "w") as f:
            f.write(f"100 100 100 100 0 7\txclock\tXClock\t{screen_command(tmp, 'xclock')}\n200 100 100 100 0 7\tother\tXClock\t\n")
        state_home(t, tmp)
        wait(lambda: len(client_list(t)) == 1, "開かない")
        t.settle(0.3)
        client_windows(t)[0].kill_client()
        t.d.sync()
        wait(lambda: not client_list(t), "閉じない")
        t.settle(0.3)
        stop_wm(t)
        eq(saved_screen(tmp), [])


@test()
def session_renamed_class(t):
    """アプリの更新で WM_CLASS が変わっても、開き直している間の登録で、コマンドを 2 つ書かない"""
    with tempfile.TemporaryDirectory() as tmp:
        os.mkdir(tmp + "/s-x-window")
        with open(tmp + "/s-x-window/settings", "w") as f:
            f.write("at-exit 1\n")
        with open(tmp + "/s-x-window/screen", "w") as f:    # D-Bus から起動されるものは、ウィンドウごとに書いてある
            f.write(f"100 100 100 100 0 0\told\tXClock\t{screen_command(tmp, 'xclock', '-name', 'new', each=True)}\n" * 2)
        state_home(t, tmp)
        wait(lambda: len(client_list(t)) == 2, "開かない")
        t.settle(0.3)
        stop_wm(t)
        eq([row[1] for row in saved_screen(tmp)], ["new", "new"])
        for w in t.root.query_tree().children:
            if w.get_wm_class() == ("new", "XClock"):
                w.kill_client()
        t.settle(0.5)
        with open(tmp + "/s-x-window/screen", "w") as f:
            f.write(f"100 100 100 100 0 7\told\tXClock\t{screen_command(tmp, 'xclock', '-name', 'new')}\n")
        t.start_wm()
        wait(lambda: len(client_list(t)) == 1, "開かない")
        t.settle(0.3)
        stop_wm(t)
        rows = saved_screen(tmp)
        eq([row[1] for row in rows], ["new", "old"])
        eq([bool(row[3]) for row in rows], [True, False])


@test()
def session_renamed_crash(t):
    """WM_CLASS が変わったアプリが開いたまま s-x-window だけが異常終了しても、2 つ目を開かない"""
    def names():
        return sorted(w.get_wm_class()[0] for w in client_windows(t))
    for each in (False, True):
        with tempfile.TemporaryDirectory() as tmp:
            state_home(t, tmp)
            stop_wm(t)
            os.mkdir(tmp + "/s-x-window")
            with open(tmp + "/s-x-window/screen", "w") as f:
                for name in ("old", "older"):           # 2 つ目は開いていないので、開く
                    f.write(f"100 100 100 100 0 {0 if each else 7 + len(name)}\t{name}\tXClock\t"
                            f"{screen_command(tmp, 'xclock', '-name', 'new' if name == 'old' else name, each=each)}\n")
            p = subprocess.Popen(["sh", "-c", screen_command(tmp, "xclock", "-name", "new", each=each)], env=t.env(),
                                 start_new_session=True, stderr=subprocess.DEVNULL)
            t.procs.append(p)
            time.sleep(0.5)
            t.start_wm()
            wait(lambda: "older" in names(), "開かない")
            time.sleep(0.7)
            t.settle()
            eq((each, names()), (each, ["new", "older"]))
            for w in client_windows(t):
                w.kill_client()
            t.settle(0.4)


@test()
def session_renamed_beside(t):
    """WM_CLASS が変わったウィンドウと変わっていないものが残っていても、まだ開いていないものの登録を残す"""
    code = """
import os, time
from Xlib import X, display
if os.path.exists("slow"):
    time.sleep(100)
d = display.Display()
for name in ("old", "new"):
    w = d.screen().root.create_window(0, 0, 80, 50, 0, X.CopyFromParent)
    w.set_wm_class(name, "Each")
    w.map()
    d.sync()
time.sleep(100)
"""
    with tempfile.TemporaryDirectory() as tmp:
        os.mkdir(tmp + "/s-x-window")
        with open(tmp + "/s-x-window/settings", "w") as f:
            f.write("at-exit 1\n")
        with open(tmp + "/each.py", "w") as f:
            f.write(code)
        state_home(t, tmp)
        cmd = screen_command(tmp, sys.executable, "each.py", each=True)
        t.procs.append(subprocess.Popen(["sh", "-c", cmd], env=t.env(), start_new_session=True, stderr=subprocess.DEVNULL))
        wait(lambda: len(client_list(t)) == 2, "開かない")
        t.wm.kill()
        t.wm.wait()
        open(tmp + "/slow", "w").close()
        with open(tmp + "/s-x-window/screen", "w") as f:
            f.write(f"100 100 80 50 0 0\told\tEach\t{cmd}\n" * 3)
        t.start_wm()
        t.settle(0.8)
        stop_wm(t)
        eq(sorted(row[1] for row in saved_screen(tmp)), ["new", "old", "old"])
        stop_in(tmp)
        t.settle(0.3)


@test()
def session_renamed_server(t):
    """WM_CLASS が変わったウィンドウを持つプロセスが、残りも開いたら、登録し直すときに二重に書かない"""
    code = """
import os, time
from Xlib import X, display
if os.path.exists("running"):                           # もう動いているプロセスに頼んで終わる
    open("ask", "w").close()
    raise SystemExit
open("running", "w").close()
d = display.Display()
def show():
    w = d.screen().root.create_window(0, 0, 80, 50, 0, X.CopyFromParent)
    w.set_wm_class("new", "Each")
    w.map()
    d.sync()
show()
while not os.path.exists("ask"):
    time.sleep(0.1)
show()
time.sleep(100)
"""
    with tempfile.TemporaryDirectory() as tmp:
        os.mkdir(tmp + "/s-x-window")
        with open(tmp + "/s-x-window/settings", "w") as f:
            f.write("at-exit 1\n")
        with open(tmp + "/server.py", "w") as f:
            f.write(code)
        state_home(t, tmp)
        cmd = screen_command(tmp, sys.executable, "server.py", each=True)
        t.procs.append(subprocess.Popen(["sh", "-c", cmd], env=t.env(), start_new_session=True, stderr=subprocess.DEVNULL))
        wait(lambda: len(client_list(t)) == 1, "開かない")
        t.wm.kill()
        t.wm.wait()
        with open(tmp + "/s-x-window/screen", "w") as f:
            f.write(f"100 100 80 50 0 0\told\tEach\t{cmd}\n" * 2)
        t.start_wm()
        wait(lambda: len(client_list(t)) == 2, "残りを開かない")
        t.settle(0.4)
        stop_wm(t)
        eq([row[1] for row in saved_screen(tmp)], ["new", "new"])
        stop_in(tmp)
        t.settle(0.3)


@test()
def session_always_fullscreen(t):
    """常に記憶するときは、全画面表示の間に最大化の状態だけが変わっても登録する"""
    with tempfile.TemporaryDirectory() as tmp:
        os.mkdir(tmp + "/s-x-window")
        with open(tmp + "/s-x-window/settings", "w") as f:
            f.write("always 1\n")
        state_home(t, tmp)
        t.run("xclock", "-name", "full")
        wait(lambda: client_list(t), "開かない")
        win = client_windows(t)[0]
        a = t.d.intern_atom

        def state(add, *names):
            message(t, win, "_NET_WM_STATE", add, *(a("_NET_WM_STATE_" + n) for n in names))
            t.settle(3)
            return [row[0].split()[4] for row in saved_screen(tmp)]
        eq(state(1, "FULLSCREEN"), ["0"])
        eq(state(1, "MAXIMIZED_VERT", "MAXIMIZED_HORZ"), ["1"])
        eq(state(0, "MAXIMIZED_VERT", "MAXIMIZED_HORZ"), ["0"])
        stop_wm(t)


@test()
def session_handed_over(t):
    """開き直したプロセスが、前から動いているプロセスに頼んで終わるアプリも、元の位置に戻す。終わるのが後でもよい"""
    code = """import os, sys, time
from Xlib import X, display
if os.path.exists("resident"):                          # 頼んで終わる
    open("asked", "w").close()
    time.sleep(0 if sys.argv[1:] == [] else float(sys.argv[1]))
    sys.exit()
open("resident", "w").close()
while not os.path.exists("asked"):
    time.sleep(0.1)
time.sleep(0.5)
d = display.Display()
w = d.screen().root.create_window(0, 0, 80, 50, 0, X.CopyFromParent)
w.set_wm_class("a", "A")
w.set_wm_normal_hints(flags=16, min_width=90, min_height=60)
w.map()
d.sync()
time.sleep(100)
"""
    for late in ("0", "2", "20"):
        with tempfile.TemporaryDirectory() as tmp:
            os.mkdir(tmp + "/s-x-window")
            with open(tmp + "/app.py", "w") as f:
                f.write(code)
            with open(tmp + "/s-x-window/screen", "w") as f:
                f.write(f"400 300 80 50 0 7\ta\tA\tcd '{tmp}' 2>/dev/null && "
                        f"exec '{shutil.which('python3')}' 'app.py' '{late}'\n")
            t.procs.append(subprocess.Popen([shutil.which("python3"), "app.py", late], cwd=tmp, env=dict(t.env(), PWD=tmp)))
            wait(lambda: os.path.exists(tmp + "/resident"), "動かない")
            state_home(t, tmp)
            wait(lambda: len(client_list(t)) == 1, "開かない")
            if late == "20":                            # 待っている間に登録しても、コマンドは 1 つだけ書く
                t.settle(0.3)
                client_windows(t)[0].configure(x=200, y=200)
                t.settle(0.8)
                with open(tmp + "/s-x-window/settings", "w") as f:
                    f.write("at-exit 1\n")
                stop_wm(t)
                eq([bool(r[3]) for r in saved_screen(tmp)], [True, False])
                break
            wait(lambda: t.frame(client_windows(t)[0])[:2] == (400, 300), "元の位置に戻さない")
            g = client_windows(t)[0].get_geometry()     # 登録したときより最小の大きさが増えていれば、それに従う
            eq((g.width, g.height), (90, 60))
            client_windows(t)[0].kill_client()
            t.d.sync()
            wait(lambda: not client_list(t), "閉じない")


@test()
def session_unsafe_later(t):
    """開き直した後で、ほかの利用者が書き換えられるようになったアプリのコマンドは、まだ開いていない分にも残さない"""
    code = """import time
from Xlib import X, display
d = display.Display()
w = d.screen().root.create_window(0, 0, 80, 50, 0, X.CopyFromParent)
w.set_wm_class("a", "A")
w.map()
d.sync()
time.sleep(100)
"""
    for mode, count in ((0o644, 2), (0o666, 0)):
        with tempfile.TemporaryDirectory() as tmp:
            os.mkdir(tmp + "/s-x-window")
            with open(tmp + "/app.py", "w") as f:
                f.write(code)
            with open(tmp + "/s-x-window/screen", "w") as f:
                f.write(f"400 300 80 50 0 7\ta\tA\tcd '{tmp}' 2>/dev/null && exec '{shutil.which('python3')}' '{tmp}/app.py'\n"
                        "200 300 80 50 0 7\tb\tA\t\n")
            state_home(t, tmp)
            wait(lambda: len(client_list(t)) == 1, "開かない")
            t.settle(0.3)
            os.chmod(tmp + "/app.py", mode)
            with open(tmp + "/s-x-window/settings", "w") as f:
                f.write("at-exit 1\n")
            stop_wm(t)
            eq(len(saved_screen(tmp)), count)
            t.start_wm()
            client_windows(t)[0].kill_client()
            t.d.sync()
            wait(lambda: not client_list(t), "閉じない")


@test()
def session_checked_again(t):
    """登録した後で書き換えられるようになったものと、登録するときの書き方と違うコマンドは、実行しない"""
    with tempfile.TemporaryDirectory() as tmp:
        for d in ("s-x-window", "ours", "theirs"):
            os.mkdir(f"{tmp}/{d}")
        os.chmod(tmp + "/theirs", 0o777)
        good = shell_file(tmp + "/ours/it's.sh", 'touch "$1"; exec xclock')
        bad = shell_file(tmp + "/theirs/a.sh", 'touch "$1"')
        os.symlink(tmp + "/theirs", tmp + "/link")
        open_file = shell_file(tmp + "/open.sh", 'touch "$1"')
        os.chmod(open_file, 0o666)
        cmd = screen_command(tmp, "sh", good, tmp + "/ran-0")
        cmds = [cmd, screen_command(tmp, "sh", bad, tmp + "/ran-1"), screen_command(tmp, "sh", open_file, tmp + "/ran-2"),
                screen_command(tmp + "/theirs", "sh", good, tmp + "/ran-3"),
                screen_command(tmp, "sh", tmp + "/link/a.sh", tmp + "/ran-4"),
                cmd.replace("ran-0", "ran-5") + f"; touch '{tmp}/ran-6'", cmd.replace("ran-0'", "ran-7"),
                f"cd '{tmp}' 2>/dev/null && touch '{tmp}/ran-8'", f"touch '{tmp}/ran-9'", f"exec snap run a; touch '{tmp}/ran-10'",
                f"exec \"$SXW_SELF\" -app calc; touch '{tmp}/ran-11'", f"cd '{tmp}' 2>/dev/null && exec 'touch' '{tmp}/ran-12'"]
        with open(tmp + "/s-x-window/screen", "w") as f:
            for c in cmds:
                f.write(f"300 200 120 120 0 0\txclock\tXClock\t{c}\n")
        state_home(t, tmp)
        wait(lambda: len(client_list(t)) == 1, "開かない")
        t.settle(1)
        eq([n for n in os.listdir(tmp) if n.startswith("ran")], ["ran-0"])
        t.log.seek(0)
        eq(t.log.read().count("飛ばす"), len(cmds) - 1)
        t.log.truncate(0)
        client_windows(t)[0].kill_client()
        t.d.sync()
        wait(lambda: not client_list(t), "閉じない")


@test()
def session_own_apps(t):
    """付属アプリも、引数を付けて開いたものも、次に始めたときに開き直す"""
    with tempfile.TemporaryDirectory() as tmp:
        os.mkdir(tmp + "/s-x-window")
        os.mkdir(tmp + "/it's")
        with open(tmp + "/s-x-window/settings", "w") as f:
            f.write("at-exit 1\n")
        state_home(t, tmp)
        t.run(t.wm_path, "-scale", "1", "-app", "calc")
        t.run(t.wm_path, "-scale", "1", "-app", "files", tmp + "/it's")
        t.procs.append(subprocess.Popen([t.wm_path, "-scale", "1", "-app", "files", "it's"], cwd=tmp, env=t.env()))
        wait(lambda: len(client_list(t)) == 3, "開かない")
        t.settle(0.5)
        stop_wm(t)
        eq(len(saved_screen(tmp)), 3)
        for w in t.root.query_tree().children:
            if w.get_wm_class() and w.get_wm_class()[1] == "S-x-window":
                w.kill_client()
        t.settle(0.5)
        t.start_wm()
        wait(lambda: sorted(w.get_wm_class()[0] for w in client_windows(t)) == ["calc", "files", "files"], "開き直さない")
        t.settle(0.3)


@test()
def session_console_command(t):
    """コンソールに書いたコマンドは、ほかの利用者が書き換えられるなら登録せず、後でそうなれば実行しない"""
    with tempfile.TemporaryDirectory() as tmp:
        os.mkdir(tmp + "/s-x-window")
        with open(tmp + "/s-x-window/settings", "w") as f:
            f.write("at-exit 1\n")
        good, bad = (shell_file(f"{tmp}/{n}.sh", f"echo >> {tmp}/{n}; sleep 100") for n in ("good", "bad"))
        os.chmod(bad, 0o666)
        state_home(t, tmp)

        def close():
            for w in t.root.query_tree().children:
                if w.get_wm_class() and w.get_wm_class()[1] == "S-x-window":
                    w.kill_client()
            t.settle(0.5)

        def ran(n):
            with open(f"{tmp}/{n}") as f:
                return len(f.read())
        for name in ("good.sh", "bad.sh"):              # 調べるのも実行するのも、起動したときのフォルダにあるもの
            t.procs.append(subprocess.Popen([t.wm_path, "-scale", "1", "-app", "console", "sh " + name], cwd=tmp, env=t.env()))
        wait(lambda: len(client_list(t)) == 2 and os.path.exists(tmp + "/good") and os.path.exists(tmp + "/bad"), "開かない")
        t.settle(0.5)
        stop_wm(t)
        eq(["good.sh" in r[3] for r in saved_screen(tmp)], [True])
        close()
        t.start_wm()
        wait(lambda: len(client_list(t)) == 1 and ran("good") == 2, "開き直さない")
        t.settle(0.5)
        stop_wm(t)
        close()
        os.chmod(good, 0o666)
        t.start_wm()
        t.settle(1)
        eq((len(client_list(t)), ran("good"), ran("bad")), (0, 2, 1))
        t.log.seek(0)
        assert "飛ばす" in t.log.read()
        t.log.truncate(0)


@test()
def edit_odd_line_ends(t):
    """文書編集: 改行ではない CR も、切り取って貼り戻せば元のまま"""
    with tempfile.TemporaryDirectory() as tmp:
        file_home(t, tmp)
        name = tmp + "/a.txt"
        for data in (b"A\r\r\nB", b"A\rB\r\nC\r\n", b"A\nB\r\nC\r"):
            with open(name, "wb") as f:
                f.write(data)
            t.run(t.wm_path, "-scale", "1", "-app", "edit", name)
            wait(lambda: app_window(t, "edit"), "開かない")
            t.settle(0.4)
            for k in ("a", "x", "v"):
                t.key("Control_L", k)
            before = os.stat(name).st_ino
            t.key("Control_L", "s")
            wait(lambda: os.stat(name).st_ino != before, "保存しない")
            t.settle(0.3)
            with open(name, "rb") as f:
                eq(f.read(), data)
            app_window(t, "edit").kill_client()
            wait(lambda: not app_window(t, "edit"), "閉じない")


@test()
def edit_paste_elsewhere(t):
    """文書編集: 改行が混ざった文書で切り取り、CR+LF の文書に貼り付けても、CR が重ならない"""
    with tempfile.TemporaryDirectory() as tmp:
        file_home(t, tmp)
        for name, data in (("a", b"A\r\nB\nC\r\n"), ("b", b"1\r\n")):
            with open(f"{tmp}/home/{name}", "wb") as f:
                f.write(data)
        t.run(t.wm_path, "-scale", "1", "-app", "edit", tmp + "/home/a")
        wait(lambda: app_window(t, "edit"), "開かない")
        t.settle(0.4)
        t.key("Control_L", "a")
        t.key("Control_L", "c")
        t.key("Control_L", "o")
        wait(lambda: app_window(t, "dialog"), "ダイアログが開かない")
        t.settle(0.3)
        t.key("b")
        t.key("Return")
        wait(lambda: not app_window(t, "dialog"), "ダイアログが閉じない")
        t.settle(0.3)
        t.key("Control_L", "v")
        t.key("Control_L", "s")
        t.settle(0.4)
        with open(tmp + "/home/b", "rb") as f:
            eq(f.read(), b"A\r\nB\r\nC\r\n1\r\n")


@test()
def edit_crash_while_saving(t):
    """文書編集: 新しい文書を書いている途中で異常終了しても、書きかけのファイルを残さない"""
    with tempfile.TemporaryDirectory() as tmp:
        file_home(t, tmp)
        name = tmp + "/home/new"
        text = ("0123456789" * 6 + "\n") * 100
        for limit, extra in (("ulimit -f 4; ", {}), ("", {}), ("", {"SXW_NO_TMPFILE": "1"})):    # 上限を超えて書くと、シグナルで終わる
            p = subprocess.Popen(["sh", "-c", limit + 'exec "$0" "$@"', t.wm_path, "-scale", "1", "-app", "edit", name],
                                 env=dict(t.env(), **extra), stderr=subprocess.DEVNULL)
            t.procs.append(p)
            wait(lambda: app_window(t, "edit"), "開かない")
            t.settle(0.4)
            own_clipboard(t, text.encode())
            t.key("Control_L", "v")
            t.settle(0.3)
            t.key("Control_L", "s")
            if limit:
                eq(p.wait(10), -signal.SIGXFSZ)
                eq([n for n in os.listdir(tmp + "/home") if n == "new" or n.startswith(".sxw")], [])
                continue
            wait(lambda: os.path.exists(name) and os.path.getsize(name) == len(text), "保存しない")
            mask = os.umask(0)
            os.umask(mask)
            eq(os.stat(name).st_mode & 0o777, 0o666 & ~mask)
            os.unlink(name)
            app_window(t, "edit").kill_client()
            wait(lambda: not app_window(t, "edit"), "閉じない")


@test()
def edit_copy_large(t):
    """文書編集: 開ける大きさの上限の文書を全部コピーしても、ほかのアプリに貼り付けられる"""
    with tempfile.TemporaryDirectory() as tmp:
        file_home(t, tmp)
        text = ("0123456789" * 10 + "\n") * ((4 << 20) // 101)
        with open(tmp + "/home/big", "w") as f:
            f.write(text)
        t.run(t.wm_path, "-scale", "1", "-app", "edit", tmp + "/home/big")
        wait(lambda: app_window(t, "edit"), "開かない")
        t.settle(1)
        t.key("Control_L", "a")
        t.key("Control_L", "c")
        t.settle(0.5)
        assert clipboard(t) == text, "違う"


@test()
def files_paste_replaced(t):
    """ファイル窓: 写している間に貼り付け先のフォルダが別のものに替わったら、新しいほうには入れない"""
    with tempfile.TemporaryDirectory() as tmp:
        file_home(t, tmp)
        os.makedirs(tmp + "/from")
        os.mkdir(tmp + "/to")
        for n in "ab":
            with open(f"{tmp}/from/{n}", "w") as f:
                f.write(n)
        os.mkdir(tmp + "/away")
        with open(tmp + "/cp", "w") as f:               # 写し終えたところで、隠したフォルダを動かし、貼り付け先を替える
            f.write(f"#!/bin/sh\n/usr/bin/cp \"$@\" || exit 1\n[ -e '{tmp}/old' ] && exit 0\nmv '{tmp}'/to/.sxw-* '{tmp}/away/'\n"
                    f"mv '{tmp}/to' '{tmp}/old' && mkdir '{tmp}/to'\n")
        os.chmod(tmp + "/cp", 0o755)
        t.run(t.wm_path, "-scale", "1", "-app", "files", tmp + "/to")
        wait(lambda: app_window(t, "files"), "開かない")
        t.settle(0.4)
        own_clipboard(t, f"x-special/nautilus-clipboard\ncopy\nfile://{tmp}/from/a\nfile://{tmp}/from/b\n".encode())
        t.key("Control_L", "v")
        dialog_button(t, 1)
        wait(lambda: os.path.exists(tmp + "/old") and sorted(os.listdir(tmp + "/old")) == ["a", "b"],
             lambda: ("初めのフォルダに入らない", os.listdir(tmp), os.listdir(tmp + "/to"), app_window(t, "dialog")))
        t.settle(0.4)
        eq((os.listdir(tmp + "/to"), os.listdir(tmp + "/away")), ([], []))
        with open(tmp + "/cp", "w") as f:               # 動かして名前も変え、元の名前で別のフォルダを作る
            f.write(f"#!/bin/sh\n/usr/bin/cp \"$@\" || exit 1\nn=$(basename '{tmp}'/from/.sxw-*)\n"
                    f"mv '{tmp}'/from/.sxw-* '{tmp}/away/moved'; mkdir \"{tmp}/away/$n\"\n")
        app_window(t, "files").kill_client()
        wait(lambda: not app_window(t, "files"), "閉じない")
        t.run(t.wm_path, "-scale", "1", "-app", "files", tmp + "/from")
        wait(lambda: app_window(t, "files"), "開かない")
        t.settle(0.4)
        own_clipboard(t, f"x-special/nautilus-clipboard\ncopy\nfile://{tmp}/old/a\n".encode())
        t.key("Control_L", "v")
        dialog_button(t, 1)
        wait(lambda: len([n for n in os.listdir(tmp + "/from") if n[0] != "."]) == 3, "写さない")
        t.settle(0.4)
        eq(len(os.listdir(tmp + "/away")), 2)


@test()
def files_self(t):
    """s-x-window が動いていないところで開いたファイル窓でも、$SXW_SELF を使うコマンドで開ける"""
    with tempfile.TemporaryDirectory() as tmp:
        file_home(t, tmp)
        os.makedirs(tmp + "/conf/s-x-window/icons")
        with open(tmp + "/conf/s-x-window/icons/txt", "w") as f:
            f.write('exec "$SXW_SELF" -app edit\n')
        os.mkdir(tmp + "/one")
        open(tmp + "/one/a.txt", "w").close()
        env = dict(t.env(), XDG_CONFIG_HOME=tmp + "/conf")
        env.pop("SXW_SELF", None)
        t.procs.append(subprocess.Popen([t.wm_path, "-scale", str(t.s), "-app", "files", tmp + "/one"], env=env))
        wait(lambda: app_window(t, "files"), "開かない")
        t.settle(0.4)
        t.key("Control_L", "a")
        t.key("Return")
        wait(lambda: app_window(t, "edit"), "文書編集で開かない")
        t.settle(0.4)


@test()
def session_forwarded(t):
    """ssh -X で開いたアプリは、WM_CLIENT_MACHINE がなくても登録しない"""
    code = """import time
from Xlib import X, display
d = display.Display()
w = d.screen().root.create_window(0, 0, 80, 50, 0, X.CopyFromParent)
w.set_wm_class("calc", "S-x-window")
w.map()
d.sync()
time.sleep(100)
"""
    with tempfile.TemporaryDirectory() as tmp:
        os.mkdir(tmp + "/s-x-window")
        with open(tmp + "/s-x-window/settings", "w") as f:
            f.write("at-exit 1\n")
        with open(tmp + "/far.py", "w") as f:
            f.write(code)
        state_home(t, tmp)
        for name, count in (("ssh", 0), ("other", 1)):
            shutil.copy(os.path.realpath(sys.executable), tmp + "/" + name)
            p = subprocess.Popen([tmp + "/" + name, tmp + "/far.py"], env=dict(t.env(), PYTHONHOME=sys.prefix),
                                 stderr=subprocess.DEVNULL)
            t.procs.append(p)
            wait(lambda: len(client_list(t)) == 1, "開かない")
            stop_wm(t)
            rows = saved_screen(tmp)
            eq((name, len(rows)), (name, count))
            assert "-app" not in str(rows), rows        # 名前が付属アプリと同じでも、取り違えない
            p.kill()
            p.wait()
            os.remove(tmp + "/s-x-window/screen")
            t.start_wm()


@test()
def session_one_group(t):
    """1 つのプロセスは、同じコマンドのほかのプロセスの分として登録したウィンドウまで取らない"""
    code = """import os, time
from Xlib import X, display
d = display.Display()
for i in range(2 if os.path.exists("two") else 1):
    w = d.screen().root.create_window(0, 0, 80, 50, 0, X.CopyFromParent)
    w.set_wm_class("a", "A")
    w.map()
    d.sync()
time.sleep(100)
"""
    with tempfile.TemporaryDirectory() as tmp:
        os.mkdir(tmp + "/s-x-window")
        with open(tmp + "/app.py", "w") as f:
            f.write(code)
        open(tmp + "/two", "w").close()
        state_home(t, tmp)
        stop_wm(t)
        t.procs.append(subprocess.Popen([shutil.which("python3"), "app.py"], cwd=tmp, env=dict(t.env(), PWD=tmp)))
        t.settle(1)
        os.remove(tmp + "/two")
        with open(tmp + "/s-x-window/screen", "w") as f:
            for g in (7, 8):
                f.write(f"{g * 40} 200 80 50 0 {g}\ta\tA\tcd '{tmp}' 2>/dev/null && exec '{shutil.which('python3')}' 'app.py'\n")
        t.start_wm()
        wait(lambda: len(client_list(t)) == 3, "もう 1 つを開かない")
        t.wm.kill()                                     # 同じコマンドの 2 つのうち、開いているウィンドウが合うほうにする
        t.wm.wait()
        t.settle(0.3)
        open(tmp + "/two", "w").close()
        with open(tmp + "/s-x-window/screen", "w") as f:
            cmd = f"cd '{tmp}' 2>/dev/null && exec '{shutil.which('python3')}' 'app.py'"
            f.write(f"10 200 80 50 0 8\ta\tA\t{cmd}\n10 200 80 50 0 7\ta\tA\t{cmd}\n10 300 80 50 0 7\ta\tA\t\n")
        t.start_wm()
        t.settle(1.5)
        eq(len(client_list(t)), 3)


@test()
def session_unknown_pids(t):
    """ウィンドウのプロセスが分からない X サーバーでは、開き直さず、登録したものを残す"""
    with tempfile.TemporaryDirectory() as tmp:
        os.mkdir(tmp + "/s-x-window")
        with open(tmp + "/s-x-window/settings", "w") as f:
            f.write("at-exit 1\n")
        run = shell_file(tmp + "/run.sh", f"touch '{tmp}/ran'; exec xclock")
        row = f"300 200 120 120 0 0\txclock\tXClock\t{screen_command(tmp, 'sh', run)}\n"
        with open(tmp + "/s-x-window/screen", "w") as f:
            f.write(row)
        for server, ran in ((("-extension", "X-Resource"), False), ((), True)):
            u = Session(start=False, server=server)
            try:
                u.wm_env = dict(u.env(), XDG_STATE_HOME=tmp)
                u.start_wm()
                time.sleep(1)
                eq(os.path.exists(tmp + "/ran"), ran)
                stop_wm(u)
                if not ran:
                    u.log.seek(0)
                    assert "プロセスを調べられない" in u.log.read()
                    u.log.truncate(0)
            finally:
                u.close()
            if not ran:
                with open(tmp + "/s-x-window/screen") as f:
                    eq(f.read(), row)


@test()
def session_startup_twin(t):
    """登録した画面と startup に同じコマンドがあっても、登録した位置には、登録した画面のために実行したほうを置く"""
    def body(u, tmp):
        state = tmp + "/s-x-window"
        os.mkdir(state)
        with open(state + "/settings", "w") as f:
            f.write("at-exit 1\n")
        with open(state + "/screen", "w") as f:
            late = shell_file(tmp + "/late.sh", "sleep 1.2; exec xclock")
            f.write(f"300 200 120 120 0 0\txclock\tXClock\t{screen_command(tmp, 'sh', late)}\n")
        stop_wm(u)
        u.wm_env = dict(u.env(), XDG_STATE_HOME=tmp)
        u.start_wm()
        wait(lambda: len(client_list(u)) >= 1, "開かない")
        u.settle(0.3)
        first = client_windows(u)[0]
        assert u.frame(first)[:2] != (300, 200), "startup のほうが位置を取った"
        wait(lambda: len(client_list(u)) == 2, "開かない")
        u.settle(0.3)
        eq(sum(u.frame(w)[:2] == (300, 200) for w in client_windows(u)), 1)
        u.press_menu(22, 15, LOGO["再起動"])
        time.sleep(0.7)
        u.settle()
        stop_wm(u)
        eq(len(saved_screen(tmp)), 1)                   # startup のほうは登録しない
    with_config("startup cd '@' && [ -e s-x-window ] && exec xclock\n", body)


@test()
def session_group_closed(t):
    """同じプロセスの 1 つ目が先に閉じても、開いていないウィンドウのコマンドを残す"""
    code = """
import sys, time
from Xlib import X, display
d = display.Display()
w = d.screen().root.create_window(0, 0, 80, 50, 0, X.CopyFromParent)
w.set_wm_class("one0", "One")
w.map()
d.sync()
time.sleep(1)
w.destroy()
d.sync()
time.sleep(100)
"""
    with tempfile.TemporaryDirectory() as tmp:
        os.mkdir(tmp + "/s-x-window")
        with open(tmp + "/one.py", "w") as f:
            f.write(code)
        cmd = screen_command(tmp, sys.executable, tmp + "/one.py")
        with open(tmp + "/s-x-window/screen", "w") as f:
            f.write(f"100 100 80 50 0 1\tone0\tOne\t{cmd}\n300 100 80 50 0 1\tone1\tOne\t\n")
        with open(tmp + "/s-x-window/settings", "w") as f:
            f.write("at-exit 1\n")
        state_home(t, tmp)
        wait(lambda: len(client_list(t)) == 1, "開かない")
        wait(lambda: not client_list(t), "閉じない")
        stop_wm(t)
        eq([r[1:] for r in saved_screen(tmp)], [["one1", "One", cmd]])


@test()
def session_after_failed_poweroff(t):
    """電源を切れなかったら、その後の変化も登録する。ほかの WM と入れ替わったときは、開き直さない"""
    with tempfile.TemporaryDirectory() as tmp:
        os.mkdir(tmp + "/s-x-window")
        with open(tmp + "/s-x-window/settings", "w") as f:
            f.write("always 1\n")
        with open(tmp + "/systemctl", "w") as f:
            f.write(f"#!/bin/sh\necho >> {tmp}/called\nexit 1\n")
        os.chmod(tmp + "/systemctl", 0o755)
        state_home(t, tmp)
        stop_wm(t)
        t.wm_env["PATH"] = tmp + ":" + t.wm_env["PATH"]
        t.start_wm()
        t.press_menu(22, 15, LOGO["終了"])
        x, y, w, h = menu_rect(t)
        t.click(x + 30, y + 2 + 16 * 3 + 8)             # 電源を切る
        wait(lambda: os.path.exists(tmp + "/called"), "systemctl を呼ばない")
        t.settle(0.3)
        open_app(t, "calc")
        wait(lambda: len(saved_screen(tmp)) == 1, "書かない")
        with open(tmp + "/s-x-window/settings", "w") as f:
            f.write("at-exit 1\n")
        app_window(t, "calc").kill_client()
        t.d.sync()
        t.settle(0.3)
        old = t.wm
        t.start_wm("-replace")
        eq(old.wait(10), 0)
        t.settle(1)
        eq((client_list(t), len(saved_screen(tmp))), ([], 1))


@test()
def session_always(t):
    """常に記憶するときは、変わってから 2 秒後に書く。電源を切る前に登録し、その後は書かない"""
    with tempfile.TemporaryDirectory() as tmp:
        os.mkdir(tmp + "/s-x-window")
        with open(tmp + "/s-x-window/settings", "w") as f:
            f.write("always 1\n")
        with open(tmp + "/s-x-window/screen", "w") as f:    # 壊れた行は読み飛ばす
            f.write("x\n1 2 3\n10 10 10 10 0\n0 0 99999 5 0 0\ta\tb\ttouch @/bad\n10 10 10 10 0 0\ta\tb\ttouch @/bad\0 x\n60 70 145 149 0 0\tcalc\tS-x-window\t"
                    'exec "$SXW_SELF" -app calc\n10 10 10 10 0 0\ta\tb\ttouch @/bad'.replace("@", tmp))
        state_home(t, tmp)
        wait(lambda: app_window(t, "calc"), "開かない")
        t.settle(0.3)
        eq(t.frame(app_window(t, "calc")), (60, 70, 145, 149))
        assert not os.path.exists(tmp + "/bad")
        open_app(t, "clock")
        wait(lambda: len(saved_screen(tmp)) == 2, "書かない")
        eq(os.stat(tmp + "/s-x-window/screen").st_mode & 0o777, 0o600)
        app_window(t, "clock").kill_client()
        t.d.sync()
        wait(lambda: len(saved_screen(tmp)) == 1, "書かない")
        with open(tmp + "/systemctl", "w") as f:
            f.write(f"#!/bin/sh\necho $* > {tmp}/called\n")
        os.chmod(tmp + "/systemctl", 0o755)
        stop_wm(t)
        t.wm_env["PATH"] = tmp + ":" + t.wm_env["PATH"]
        app_window(t, "calc").kill_client()
        t.d.sync()
        t.start_wm()
        wait(lambda: app_window(t, "calc"), "開かない")
        t.settle(0.3)
        t.press_menu(22, 15, LOGO["終了"])
        x, y, w, h = menu_rect(t)
        t.click(x + 30, y + 2 + 16 * 3 + 8)             # 電源を切る
        wait(lambda: os.path.exists(tmp + "/called"), "systemctl を呼ばない")
        app_window(t, "calc").kill_client()             # アプリが先に終わっていく
        t.d.sync()
        t.settle(2.5)
        eq(len(saved_screen(tmp)), 1)
        t.press_menu(22, 15, LOGO["シェル情報"])   # 電源が切れずに使い続けたら、また登録する
        wait(lambda: saved_screen(tmp) == [], "書かない")
        stop_wm(t)


def file_home(t, tmp):
    """ホームとごみ箱を tmp に置き、xdg-open と udisksctl を偽物にする"""
    os.makedirs(tmp + "/home/書類/中")
    for name, mode in (("メモ.txt", 0o644), ("b c.txt", 0o644), ("run", 0o755), (".hidden", 0o644)):
        with open(tmp + "/home/" + name, "w") as f:
            f.write(name)
        os.chmod(tmp + "/home/" + name, mode)
    for name in ("xdg-open", "udisksctl"):
        with open(f"{tmp}/{name}", "w") as f:
            f.write(f'#!/bin/sh\nprintf "%s\\n" "$@" > {tmp}/{name}.new; mv {tmp}/{name}.new {tmp}/{name}.log\n')
        os.chmod(f"{tmp}/{name}", 0o755)
    old = t.env()
    t.env = lambda: dict(old, HOME=tmp + "/home", XDG_DATA_HOME=tmp + "/data", PATH=tmp + ":" + old["PATH"],
                         SXW_MOUNTINFO=tmp + "/mounts", SXW_SELF=t.wm_path)


def item_at(t, win, i, columns=4):
    """ファイル窓の i 番目の絵の中央"""
    x, y, _, _ = t.frame(win)
    return x + (1 + 80 * (i % columns) + 40) * t.s, y + (22 + 27 + 56 * (i // columns) + 15) * t.s


def file_menu(t, at, row):
    t.press_menu(*at, 16 * row + 10)
    t.settle(0.25)


def dialog_button(t, n, title=None):
    """ダイアログの右から n 番目 (0 から) のボタンを押す。どれも 2 文字"""
    wait(lambda: app_window(t, "dialog"), "ダイアログが開かない")
    t.settle(0.3)
    win = app_window(t, "dialog")
    x, y, w, h = t.frame(win)
    t.click(x + w - (4 + 10 + 18 + 42 * n) * t.s, y + h - (4 + 17) * t.s)
    wait(lambda: win.id not in client_list(t), "ダイアログが閉じない")      # 続けて別のものが開くことがある
    t.settle(0.3)


def app_windows(t, name):
    found = []
    for w in client_windows(t):
        try:
            if w.get_wm_class()[0] == name: found.append(w)
        except (error.BadWindow, TypeError):            # 調べている間に閉じた
            pass
    return found


@test(1, 2)
def files_app(t):
    """ファイル窓: 並び方、選択、開く、上のフォルダ"""
    s = t.s
    with tempfile.TemporaryDirectory() as tmp:
        file_home(t, tmp)
        win = open_app(t, "files")
        x, y, w, h = t.frame(win)
        eq((w, h), (386 * s, (240 + 41) * s))
        x, y = x + s, y + 22 * s
        t.check(x, y, [(W, 0, 19, 383, 19), (K, 0, 20, 383, 20), (W, 366, 21, 381, 21), (K, 382, 23, 383, 239)])

        def labels():
            """名前を反転して (選んで) あるもの"""
            t.move(0, 0)
            t.settle(0.1)
            t.grab()
            return [i for i in range(4) if t.px(x + (80 * i + 40) * s, y + (27 + 33) * s) == K]
        eq(labels(), [])
        t.click(*item_at(t, win, 1))
        eq(labels(), [1])
        t.key("Right")
        eq(labels(), [2])
        t.key("Control_L", "a")
        eq(labels(), [0, 1, 2, 3])
        t.click(x + 200 * s, y + 200 * s)
        eq(labels(), [])
        t.click(*item_at(t, win, 1))                    # 書類、b c.txt、run、メモ.txt の順
        t.key("Return")
        wait(lambda: os.path.exists(tmp + "/xdg-open.log"), "ファイルを開かない")
        with open(tmp + "/xdg-open.log") as f:
            eq(f.read(), tmp + "/home/b c.txt\n")
        t.move(*item_at(t, win, 0))
        for _ in range(2):
            t.press()
            t.release()
        wait(lambda: len(app_windows(t, "files")) == 2, "フォルダが開かない")
        t.settle(0.4)
        inner = [w for w in app_windows(t, "files") if w.id != win.id][0]
        eq(inner.get_full_text_property(t.d.intern_atom("_NET_WM_NAME")), "書類")
        ix, iy, _, _ = t.frame(inner)
        t.click(ix + 13 * s, iy + 32 * s)               # 上のフォルダ。いままでいたところを選ぶ
        t.settle(0.2)
        eq(inner.get_full_text_property(t.d.intern_atom("_NET_WM_NAME")), "home")
        x, y = ix + s, iy + 22 * s
        eq(labels(), [0])


@test()
def files_operations(t):
    """ファイル窓: 名前、フォルダ、コピー、移動、ごみ箱"""
    with tempfile.TemporaryDirectory() as tmp:
        file_home(t, tmp)
        home = tmp + "/home"

        def tree():
            return sorted(os.path.relpath(os.path.join(a, n), home) for a, d, f in os.walk(home) for n in d + f)
        base = tree()
        win = open_app(t, "files")
        empty = (t.frame(win)[0] + 200, t.frame(win)[1] + 240)
        file_menu(t, empty, 8)                          # フォルダを作る
        for k in ("n", "e", "w"):
            t.key(k)
        t.key("Return")
        wait(lambda: os.path.isdir(home + "/new"), "フォルダができない")
        t.settle(0.3)                                   # new、書類、b c.txt、run、メモ.txt の順
        t.key("F2")                                     # 作ったものが選ばれている。同じ名前には変えられない
        wait(lambda: app_window(t, "dialog"), "名前を尋ねない")
        t.settle(0.3)
        for k in ("r", "u", "n"):
            t.key(k)
        t.key("Return")
        t.settle(0.4)
        t.key("Return")                                 # 「同じ名前のものがある」
        t.settle(0.4)
        t.key("Control_L", "a")
        t.key("d")
        dialog_button(t, 1)                             # 確認
        eq(tree(), sorted(base + ["d"]))
        file_menu(t, item_at(t, win, 2), 4)             # b c.txt をコピー
        t.move(*empty)                                  # メニューを開いている間も渡す
        t.press(3)
        t.settle(0.3)
        assert "b%20c.txt" in clipboard(t)
        t.move(empty[0] - 100, empty[1] - 3)
        t.release(3)
        t.settle(0.3)
        eq(clipboard(t), f"x-special/nautilus-clipboard\ncopy\nfile://{home}/b%20c.txt\n")
        file_menu(t, empty, 5)                          # 同じ場所に貼り付けると、別の名前になる
        wait(lambda: os.path.exists(home + "/b c (2).txt"), "コピーしない")
        t.settle(0.5)
        file_menu(t, item_at(t, win, 2), 3)             # 切り取り (d、書類、b c (2).txt、b c.txt …)
        t.run(t.wm_path, "-scale", "1", "-app", "files", home + "/d")
        wait(lambda: len(app_windows(t, "files")) == 2, "開かない")
        t.settle(0.4)
        t.key("Control_L", "v")
        wait(lambda: os.path.exists(home + "/d/b c (2).txt"), "移動しない")
        t.settle(0.5)
        eq(tree(), sorted(base + ["d", "d/b c (2).txt"]))
        t.key("Escape")
        wait(lambda: len(app_windows(t, "files")) == 1, "閉じない")
        t.settle(1.2)
        t.click(*item_at(t, win, 0))                    # d をごみ箱に入れる
        t.key("Delete")
        wait(lambda: not os.path.exists(home + "/d"), "ごみ箱に入れない")
        with open(tmp + "/data/Trash/info/d.trashinfo") as f:
            lines = f.read().splitlines()
        eq(lines[:2], ["[Trash Info]", f"Path={home}/d"])
        t.settle(0.3)
        t.key("Escape")
        os.rename(home + "/run", tmp + "/data/Trash/files/run")     # 記録のないもの
        trash = open_app(t, "trash")
        eq(len(client_list(t)), 1)
        file_menu(t, item_at(t, trash, 1), 0)           # 記録がないので、元に戻せない
        dialog_button(t, 0)
        file_menu(t, item_at(t, trash, 0), 0)
        wait(lambda: os.path.exists(home + "/d/b c (2).txt"), "元に戻さない")
        t.settle(0.5)
        eq(os.listdir(tmp + "/data/Trash/info"), [])
        t.key("Control_L", "a")
        t.key("Delete")
        dialog_button(t, 0)                             # 取消
        eq(os.listdir(tmp + "/data/Trash/files"), ["run"])
        file_menu(t, item_at(t, trash, 0), 3)           # 空にする。確認の間に入れ替わったものは消さない
        wait(lambda: app_window(t, "dialog"), "確認しない")
        ran = tmp + "/data/Trash/files/run"
        os.rename(ran, home + "/kept")
        with open(ran, "w") as f:
            f.write("new")
        dialog_button(t, 1)
        t.settle(0.8)
        with open(ran) as f:
            eq(f.read(), "new")
        os.remove(home + "/kept")
        t.key("Return")                                 # 「できないものがあった」
        os.remove(ran)
        os.mkdir(tmp + "/data/Trash/files/z")
        time.sleep(1.5)
        file_menu(t, item_at(t, trash, 0), 3)           # 確認の間に、フォルダの中に足された
        wait(lambda: app_window(t, "dialog"), "確認しない")
        open(tmp + "/data/Trash/files/z/more", "w").close()
        dialog_button(t, 1)
        dialog_button(t, 0)
        eq((os.listdir(tmp + "/data/Trash/files/z"), len(os.listdir(tmp + "/data/Trash"))), (["more"], 2))
        files = tmp + "/data/Trash/files"
        os.link(files + "/z/more", files + "/z2")       # ハードリンクも一緒に消える
        os.mkfifo(tmp + "/data/Trash/info/z.trashinfo")     # 記録が正しくなくても止まらない
        if os.getuid():                                 # 書き込めないフォルダがあれば、一部だけを消さない
            os.mkdir(files + "/z3")
            open(files + "/z3/a", "w").close()
            os.mkdir(files + "/z3/b")
            open(files + "/z3/b/c", "w").close()
            os.chmod(files + "/z3/b", 0o555)
            time.sleep(1.3)
            file_menu(t, item_at(t, trash, 0), 3)
            dialog_button(t, 1)
            dialog_button(t, 0)
            eq((os.listdir(files), sorted(os.listdir(files + "/z3"))), (["z3"], ["a", "b"]))
            os.chmod(files + "/z3/b", 0o755)
        time.sleep(1.3)
        file_menu(t, item_at(t, trash, 0), 3)
        dialog_button(t, 1)
        wait(lambda: not os.listdir(tmp + "/data/Trash/files"), "空にしない")
        eq(tree(), sorted(set(base) - {"run"} | {"d", "d/b c (2).txt"}))


@test()
def files_paste(t):
    """一緒に貼り付けるものどうしも重ならない。ふつうの文章では動かさない。長い名前もごみ箱に入れられる"""
    with tempfile.TemporaryDirectory() as tmp:
        file_home(t, tmp)
        to, src, other = tmp + "/to", tmp + "/src", tmp + "/other"
        for d in (to, src, other):
            os.mkdir(d)
        for path, text in ((to + "/a.txt", "0"), (src + "/a.txt", "1"), (src + "/a (2).txt", "2"), (other + "/a.txt", "3")):
            with open(path, "w") as f:
                f.write(text)
        uris = f"file://{src}/a.txt\nfile://{src}/a%20(2).txt\nfile://{other}/a.txt\n"
        t.run(t.wm_path, "-scale", "1", "-app", "files", to)
        wait(lambda: app_window(t, "files"), "開かない")
        t.settle(0.4)
        own_clipboard(t, ("cut\n" + uris).encode())
        t.key("Control_L", "v")
        t.settle(0.7)
        eq((os.listdir(to), len(os.listdir(src))), (["a.txt"], 2))
        own_clipboard(t, ("x-special/nautilus-clipboard\ncopy\n" + uris).encode())
        t.key("Control_L", "v")
        dialog_button(t, 1)                             # ほかのアプリから来たものは、確かめてから写す
        wait(lambda: len(os.listdir(to)) == 4, "コピーしない")
        t.settle(0.5)
        def read(name):
            with open(to + "/" + name) as f:
                return f.read()
        eq(read("a.txt"), "0")
        eq(sorted(map(read, os.listdir(to))), ["0", "1", "2", "3"])
        for n in os.listdir(to):
            os.remove(to + "/" + n)
        with open(to + "/a.txt", "w") as f:             # 切り取った後で別のファイルに替わると、動かさない
            f.write("cut")
        os.mkdir(to + "/in")
        time.sleep(1.3)
        t.key("Control_L", "a")
        t.key("Control_L", "x")
        os.rename(to + "/a.txt", src + "/older")
        with open(to + "/a.txt", "w") as f:
            f.write("other")
        t.run(t.wm_path, "-scale", "1", "-app", "files", to + "/in")
        wait(lambda: len(app_windows(t, "files")) == 2, "開かない")
        t.settle(0.4)
        t.key("Control_L", "v")                         # in を in の中へも入れない
        t.settle(0.8)
        eq((sorted(os.listdir(to)), os.listdir(to + "/in")), (["a.txt", "in"], []))
        for _ in range(2):                              # 「できないものがあった」
            if app_window(t, "dialog"):
                t.key("Return")
                t.settle(0.4)
        t.key("Escape")
        wait(lambda: len(app_windows(t, "files")) == 1, "閉じない")
        os.rmdir(to + "/in")
        os.remove(to + "/a.txt")
        time.sleep(1.3)
        with open(to + "/a.txt", "w") as f:             # 同じ名前の別のファイルに替わると、選んだままにしない
            f.write("new")
        time.sleep(1.3)
        t.key("Control_L", "a")
        os.rename(to + "/a.txt", src + "/old")
        with open(to + "/a.txt", "w") as f:
            f.write("newer")
        time.sleep(1.4)
        t.key("Delete")
        t.settle(0.5)
        eq(os.listdir(to), ["a.txt"])
        os.remove(to + "/a.txt")
        time.sleep(1.3)
        own_clipboard(t, f"x-special/nautilus-clipboard\ncut\nfile://{src}/old%00.txt\n".encode())
        t.key("Control_L", "v")
        dialog_button(t, 0)                             # %00 で切れた名前のものを動かさない
        eq((os.listdir(to), os.path.exists(src + "/old")), ([], True))
        with open(src + "/moved", "w") as f:            # ほかのアプリで切り取ったものは、確かめてから動かす
            f.write("m")
        own_clipboard(t, f"x-special/nautilus-clipboard\ncut\nfile://{src}/moved\n".encode())
        t.key("Control_L", "v")
        dialog_button(t, 0)                             # 取消
        eq(os.listdir(to), [])
        t.key("Control_L", "v")
        dialog_button(t, 1)
        wait(lambda: os.listdir(to) == ["moved"], "動かさない")
        t.settle(0.5)
        os.remove(to + "/moved")
        time.sleep(1.3)
        long = "あ" * 85                                 # 255 バイト
        open(to + "/" + long, "w").close()
        time.sleep(1.3)
        t.key("Control_L", "a")
        t.key("Control_L", "c")                         # 同じ場所に写すと、番号の分だけ短くする
        t.key("Control_L", "v")
        wait(lambda: sorted(os.listdir(to)) == sorted([long, "あ" * 83 + " (2)"]), "短くしない")
        t.settle(0.5)
        os.remove(to + "/" + "あ" * 83 + " (2)")
        time.sleep(1.3)
        t.key("Control_L", "a")
        t.key("Delete")
        wait(lambda: not os.listdir(to), "ごみ箱に入れない")
        eq(len(os.listdir(tmp + "/data/Trash/files")), 1)
        t.key("Escape")
        t.run(t.wm_path, "-scale", "1", "-app", "files", tmp + "/data/Trash")
        wait(lambda: app_window(t, "files"), "開かない")
        t.settle(0.4)
        t.key("Control_L", "a")                         # ごみ箱そのものは入れない
        t.key("Delete")
        t.settle(0.5)
        eq(sorted(os.listdir(tmp + "/data/Trash")), ["files", "info"])
        t.key("Escape")
        os.rename(tmp + "/data/Trash", tmp + "/data/old")
        os.mkdir(src + "/files")
        open(src + "/files/keep", "w").close()
        for link, target in (("Trash", src), ("Trash/files", src + "/files")):      # ほかの場所へのリンクなら、中を見せない
            if link == "Trash/files":
                os.remove(tmp + "/data/Trash")
                os.mkdir(tmp + "/data/Trash")
            os.symlink(target, tmp + "/data/" + link)
            t.settle(0.3)
            trash = open_app(t, "trash")
            file_menu(t, item_at(t, trash, 0), 3)
            t.settle(0.3)
            assert not app_window(t, "dialog"), "リンク先を消そうとした"
            eq(os.listdir(src + "/files"), ["keep"])
            t.key("Escape")
            t.key("Escape")
            wait(lambda: not app_window(t, "trash"), "閉じない")


@test()
def files_replaced_folder(t):
    """開いているフォルダが別のものに替わったら (ドライブが外れたときなど)、そこへは移さない。上へ移ると、元のフォルダが見える"""
    with tempfile.TemporaryDirectory() as tmp:
        file_home(t, tmp)
        to, src = tmp + "/many/z", tmp + "/src"
        os.makedirs(to)
        os.mkdir(src)
        for i in range(60):
            os.mkdir(f"{tmp}/many/a{i:02}")
        open(src + "/a.txt", "w").close()
        t.run(t.wm_path, "-scale", "1", "-app", "files", to)
        wait(lambda: app_window(t, "files"), "開かない")
        t.settle(0.4)
        win = app_window(t, "files")

        x0, y0, _, _ = t.frame(win)

        def swap():
            os.rename(to, tmp + "/gone")
            os.mkdir(to)

        own_clipboard(t, f"x-special/nautilus-clipboard\ncut\nfile://{src}/a.txt\n".encode())
        t.key("Control_L", "v")
        wait(lambda: app_window(t, "dialog"), "確かめない")
        swap()
        dialog_button(t, 1)
        dialog_button(t, 0)                             # 「できないものがあった」
        eq((os.listdir(src), os.listdir(to), os.listdir(tmp + "/gone")), (["a.txt"], [], []))
        time.sleep(1.3)
        t.key("Control_L", "v")                         # 確かめる間に、切り取ったものが替わる
        wait(lambda: app_window(t, "dialog"), "確かめない")
        open(src + "/new", "w").close()
        os.rename(src + "/new", src + "/a.txt")
        dialog_button(t, 1)
        dialog_button(t, 0)
        eq((os.listdir(src), os.listdir(to)), (["a.txt"], []))
        t.key("Control_L", "v")                         # 読み直した後は、いまのフォルダに入れる
        dialog_button(t, 1)
        wait(lambda: os.listdir(to) == ["a.txt"], "動かさない")
        t.settle(0.5)
        os.remove(to + "/a.txt")
        os.rmdir(to)
        os.mkdir(tmp + "/one")
        os.symlink(tmp + "/one", to)                    # リンクに替わり、その後で指す先が替わる
        time.sleep(1.3)
        t.key("Control_L", "a")
        file_menu(t, (x0 + 40, y0 + 100), 8)            # フォルダを作る
        wait(lambda: app_window(t, "dialog"), "名前を尋ねない")
        os.rename(tmp + "/one", tmp + "/two")
        os.mkdir(tmp + "/one")
        t.key("Return")
        t.settle(0.4)
        eq((os.listdir(tmp + "/one"), os.listdir(tmp + "/two")), ([], []))
        t.key("Return")                                 # 「別のものに替わった」
        t.settle(0.3)
        t.key("Escape")
        wait(lambda: not app_window(t, "dialog"), "閉じない")
        os.remove(to)
        os.mkdir(to)
        time.sleep(1.3)
        t.key("BackSpace")
        t.settle(0.4)
        t.move(0, 0)
        t.settle(0.1)
        t.grab()
        x, y, w, h = t.frame(win)

        def label(a, b):                                # 選んだ名前の左端。13 画素の黒い縦の線
            return [t.px(x + a, y + b + k) == K for k in range(-1, 14)] == [False] + [True] * 13 + [False]
        assert any(label(a, b) for a in range(8, w - 40) for b in range(56, h - 20)), "選んだものが見えない"


@test()
def trash_of_unplugged_drive(t):
    """別のドライブから入れたものは、そのドライブがつながっていなければ、元に戻さない"""
    if os.stat("/dev/shm").st_dev == os.stat(tempfile.gettempdir()).st_dev:
        return
    with tempfile.TemporaryDirectory() as tmp, tempfile.TemporaryDirectory(dir="/dev/shm") as far:
        file_home(t, tmp)
        open(far + "/a.txt", "w").close()
        t.run(t.wm_path, "-scale", "1", "-app", "files", far)
        wait(lambda: app_window(t, "files"), "開かない")
        t.settle(0.4)
        t.key("Control_L", "a")
        t.key("Delete")
        info = tmp + "/data/Trash/info/a.txt.trashinfo"
        wait(lambda: not os.listdir(far) and os.path.exists(info), "移さない")
        t.settle(0.5)
        with open(info) as f:
            record = f.read()
        eq(record.splitlines()[3:], ["X-SXW-Drive=/dev/shm"])
        win = open_app(t, "trash")
        with open(info, "w") as f:                      # 何もつながっていないフォルダ
            f.write(record.replace("=/dev/shm\n", f"={far}\n"))
        file_menu(t, item_at(t, win, 0), 0)
        dialog_button(t, 0)
        eq((os.listdir(far), os.path.exists(info)), ([], True))
        with open(info, "w") as f:
            f.write(record)
        file_menu(t, item_at(t, win, 0), 0)
        wait(lambda: os.listdir(far) == ["a.txt"], "元に戻さない")


@test()
def files_copy_source_changed(t):
    """コピーした後で、入っていたフォルダが別のものに替わっていれば、同じ名前のファイルがあっても写さない"""
    with tempfile.TemporaryDirectory() as tmp:
        file_home(t, tmp)
        for d in ("from", "to"):
            os.mkdir(f"{tmp}/{d}")
        shell = lambda: open(tmp + "/from/a", "w").close()
        shell()
        t.run(t.wm_path, "-scale", str(t.s), "-app", "files", tmp + "/from")
        wait(lambda: app_window(t, "files"), "開かない")
        t.settle(0.4)
        first = app_window(t, "files")
        t.key("Control_L", "a")
        t.key("Control_L", "c")
        t.settle(0.3)
        t.run(t.wm_path, "-scale", str(t.s), "-app", "files", tmp + "/to")
        wait(lambda: len(app_windows(t, "files")) == 2, "開かない")
        t.settle(0.4)
        t.key("Control_L", "v")                         # 替わっていなければ、確かめずに写す
        wait(lambda: os.listdir(tmp + "/to") == ["a"], "写さない")
        time.sleep(1.3)
        os.rename(tmp + "/from", tmp + "/away")
        os.mkdir(tmp + "/from")
        shell()
        t.key("Control_L", "v")
        dialog_button(t, 0)
        t.settle(0.5)
        eq(os.listdir(tmp + "/to"), ["a"])
        first.kill_client()


@test()
def files_rename_link(t):
    """大文字と小文字だけが違う名前のハードリンクがあれば、その名前には変えられない"""
    with tempfile.TemporaryDirectory() as tmp:
        file_home(t, tmp)
        os.mkdir(tmp + "/two")
        open(tmp + "/two/a", "w").close()
        os.link(tmp + "/two/a", tmp + "/two/A")
        t.run(t.wm_path, "-scale", str(t.s), "-app", "files", tmp + "/two")
        wait(lambda: app_window(t, "files"), "開かない")
        t.settle(0.4)
        t.click(*item_at(t, app_window(t, "files"), 0))
        shown = []
        for name in (("a",), ("Shift_L", "a")):         # どちらが先に並んでも、片方はもう一方の名前になる
            t.key("F2")
            wait(lambda: app_window(t, "dialog"), "名前を尋ねない")
            t.settle(0.3)
            t.key(*name)
            t.key("Return")
            t.settle(0.4)
            shown.append(len(app_windows(t, "dialog")))
            while app_window(t, "dialog"):
                t.key("Escape")
                t.settle(0.3)
        eq((sorted(shown), sorted(os.listdir(tmp + "/two"))), ([0, 1], ["A", "a"]))


@test()
def files_damaged_copy(t):
    """別のドライブへ写したものが欠けていれば、元のものを消さない。戻す前に同じ名前ができていれば、番号を付けて戻す"""
    if os.stat("/dev/shm").st_dev == os.stat(tempfile.gettempdir()).st_dev:
        return
    with tempfile.TemporaryDirectory() as tmp, tempfile.TemporaryDirectory(dir="/dev/shm") as far:
        file_home(t, tmp)
        name = "n" * 235
        with open(tmp + "/cp", "w") as f:               # 写した後で、1 つがなくなる
            f.write(f"#!/bin/sh\n/usr/bin/cp \"$@\" || exit 1\nfor x; do :; done\n"
                    f"[ -e '{tmp}/lose' ] && /usr/bin/rm \"$x/b\"\nexit 0\n")
        trash = tmp + "/data/Trash/files"
        os.chmod(tmp + "/cp", 0o755)
        os.mkdir(far + "/from")                         # 写している間に、同じ名前のフォルダができる
        os.mkdir(far + "/to")
        os.mkdir(far + "/from/d")
        os.mkdir(far + "/from/d/in")
        os.chmod(far + "/from/d", 0o555)                # 書き込めないフォルダも写せる
        with open(tmp + "/cp") as f:
            script = f.read()
        with open(tmp + "/cp", "w") as f:
            f.write(script.replace("exit 0\n", f"[ -e '{tmp}/race' ] && /usr/bin/mkdir '{far}/to/d'\nexit 0\n"))
        open(tmp + "/race", "w").close()
        t.run(t.wm_path, "-scale", "1", "-app", "files", far + "/to")
        wait(lambda: app_window(t, "files"), "開かない")
        t.settle(0.4)
        own_clipboard(t, f"x-special/nautilus-clipboard\ncopy\nfile://{far}/from/d\n".encode())
        t.key("Control_L", "v")
        dialog_button(t, 1)
        dialog_button(t, 0)                             # 「できないものがあった」
        eq((os.listdir(far + "/to"), os.listdir(far + "/to/d")), (["d"], []))
        os.remove(tmp + "/race")
        os.rmdir(far + "/to/d")
        time.sleep(1.3)
        t.key("Control_L", "v")
        dialog_button(t, 1)
        wait(lambda: os.listdir(far + "/to") == ["d"], "写さない")
        t.settle(0.4)
        eq((os.listdir(far + "/to/d"), os.stat(far + "/to/d").st_mode & 0o777), (["in"], 0o555))
        app_window(t, "files").kill_client()
        wait(lambda: not app_window(t, "files"), "閉じない")
        for d in ("from", "to"):
            os.chmod(f"{far}/{d}/d", 0o755)
            shutil.rmtree(f"{far}/{d}")
        os.mkdir(far + "/d")
        for n in ("a", "b"):
            open(f"{far}/d/{n}", "w").close()
        open(tmp + "/lose", "w").close()
        with open(tmp + "/cp") as f:
            script = f.read()
        with open(tmp + "/cp", "w") as f:
            f.write(script.replace("/usr/bin/cp", f"[ -e '{tmp}/slow' ] && sleep 1\n/usr/bin/cp", 1))
        open(tmp + "/slow", "w").close()
        t.run(t.wm_path, "-scale", "1", "-app", "files", far)
        wait(lambda: app_window(t, "files"), "開かない")
        t.settle(0.4)
        t.key("Control_L", "a")
        t.key("Delete")
        t.key("Escape")                                 # 途中で閉じても、できなかったことを知らせる
        wait(lambda: not app_windows(t, "files"), "閉じない")
        dialog_button(t, 0)
        eq((os.listdir(far), sorted(os.listdir(far + "/d"))), (["d"], ["a", "b"]))
        os.remove(tmp + "/slow")
        wait(lambda: not app_window(t, "files"), "終わらない")
        t.run(t.wm_path, "-scale", "1", "-app", "files", far)
        wait(lambda: app_window(t, "files"), "開かない")
        t.settle(0.4)
        t.key("Control_L", "a")
        t.key("Delete")
        dialog_button(t, 0)
        eq((os.listdir(far), sorted(os.listdir(far + "/d")), os.listdir(tmp + "/data/Trash/files")), (["d"], ["a", "b"], []))
        os.remove(tmp + "/lose")
        for leases in (True, False):                    # 消し始めた後で、書き込むために開いたものは残す
            if not leases:                              # リースを使えないファイルシステムと同じにする
                app_window(t, "files").kill_client()
                wait(lambda: not app_window(t, "files"), "閉じない")
                t.procs.append(subprocess.Popen([t.wm_path, "-scale", "1", "-app", "files", far], env=dict(t.env(), SXW_NO_LEASE="1")))
                wait(lambda: app_window(t, "files"), "開かない")
                t.settle(0.4)
            os.mkdir(far + "/many")
            for i in range(5000):
                open(f"{far}/many/{i}", "w").close()
            many = os.open(far + "/many", os.O_RDONLY)
            last = os.listdir(many)[0]                      # 一覧の後ろのものから消える
            wrote = []

            def write():
                while len(os.listdir(many)) == 5000:
                    pass
                out = os.open(last, os.O_WRONLY, dir_fd=many)
                time.sleep(1)
                wrote.append(os.write(out, b"late"))
                os.close(out)
            time.sleep(1.3)
            t.click(*item_at(t, app_window(t, "files"), 1))
            thread = threading.Thread(target=write, daemon=True)
            thread.start()
            t.key("Delete")
            dialog_button(t, 0)
            thread.join(5)
            os.close(many)
            with open(f"{far}/many/{last}") as f:
                eq((f.read(), wrote), ("late", [4]))
            shutil.rmtree(far + "/many")
            shutil.rmtree(trash)
            shutil.rmtree(tmp + "/data/Trash/info")
        os.rename(far + "/d", far + "/" + name)
        time.sleep(1.3)
        t.key("Control_L", "a")
        t.key("Delete")
        wait(lambda: os.listdir(trash) == [name] and not os.listdir(far), "移さない")
        t.settle(0.5)
        info = f"{tmp}/data/Trash/info/{name}.trashinfo"
        with open(info) as f:
            record = f.read()
        with open(info, "w") as f:                      # ドライブが外れていても、消すことはできる
            f.write(record.replace("Drive=/dev/shm", "Drive=" + far))
        for i in range(5000):
            open(f"{trash}/{name}/{i}", "w").close()
        fd = os.open(f"{trash}/{name}", os.O_RDONLY)
        count = len(os.listdir(fd))

        def intrude():                                  # 消し始めた後で、中に足し、同じ名前のものも作る
            while len(os.listdir(fd)) == count:
                pass
            os.close(os.open("late", os.O_CREAT | os.O_WRONLY, dir_fd=fd))
            open(f"{trash}/{name}", "w").close()
        win = open_app(t, "trash")
        file_menu(t, item_at(t, win, 0), 3)
        wait(lambda: app_window(t, "dialog"), "確かめない")
        thread = threading.Thread(target=intrude, daemon=True)
        thread.start()
        dialog_button(t, 1)
        dialog_button(t, 0)
        thread.join(5)
        os.close(fd)
        eq(sorted(os.listdir(trash)), [name, name + " (2)"])
        eq(os.listdir(f"{trash}/{name} (2)"), ["late"])
        eq(os.listdir(tmp + "/data/Trash/info"), [name + " (2).trashinfo"])     # 記録は、元のもののほうに付く
        time.sleep(1.3)
        file_menu(t, item_at(t, win, 0), 3)
        dialog_button(t, 1)
        wait(lambda: not os.listdir(trash), "消さない")


@test()
def files_from_other_drive(t):
    """別のドライブからごみ箱へ移す間、写している途中のものは見えない。ダイアログの間に親を閉じる求めも通る"""
    if os.stat("/dev/shm").st_dev == os.stat(tempfile.gettempdir()).st_dev:
        return
    with tempfile.TemporaryDirectory() as tmp, tempfile.TemporaryDirectory(dir="/dev/shm") as far:
        file_home(t, tmp)
        with open(far + "/a.txt", "w") as f:
            f.write("a")
        with open(tmp + "/cp", "w") as f:               # 写している間に、元のものが変わる
            f.write(f"#!/bin/sh\n/usr/bin/cp \"$@\" || exit 1\n[ -e '{tmp}/calm' ] || echo more >> '{far}/a.txt'\n")
        os.chmod(tmp + "/cp", 0o755)
        t.run(t.wm_path, "-scale", "1", "-app", "files", far)
        wait(lambda: app_window(t, "files"), "開かない")
        t.settle(0.4)
        trash = tmp + "/data/Trash"
        t.key("Control_L", "a")
        t.key("Delete")
        dialog_button(t, 0)
        eq((os.listdir(far), os.listdir(trash + "/files"), os.listdir(trash + "/info"), len(os.listdir(trash))),
           (["a.txt"], [], [], 2))
        open(tmp + "/calm", "w").close()
        with open(far + "/a.txt", "a"):                 # 書き込むために開いている間は、移さない
            time.sleep(1.3)
            t.key("Control_L", "a")
            t.key("Delete")
            dialog_button(t, 0)
            eq((os.listdir(far), os.listdir(trash + "/files"), os.listdir(trash + "/info")), (["a.txt"], [], []))
        time.sleep(1.3)
        t.key("Control_L", "a")
        t.key("Delete")
        wait(lambda: not os.listdir(far), "移さない")
        t.settle(0.4)
        eq((os.listdir(trash + "/files"), os.listdir(trash + "/info"), sorted(os.listdir(trash))),
           (["a.txt"], ["a.txt.trashinfo"], ["files", "info"]))
        with open(tmp + "/mounts", "w") as f:           # 中に別のものがマウントしてあれば、消さない
            f.write(f"9 1 8:1 / {trash}/files/a.txt/in rw - ext4 /dev/sda1 rw\n")
        win = open_app(t, "trash")
        file_menu(t, item_at(t, win, 0), 3)
        dialog_button(t, 1)
        dialog_button(t, 0)
        eq(os.listdir(trash + "/files"), ["a.txt"])
        t.key("Escape")
        wait(lambda: not app_window(t, "trash"), "閉じない")
        os.remove(tmp + "/mounts")
        os.symlink("../nowhere", far + "/broken")       # リンクは、指している先に関係なく、それ自体を移す
        os.symlink("a.txt", far + "/link")
        time.sleep(2)
        t.key("Control_L", "a")
        t.key("Delete")
        wait(lambda: not os.listdir(far), "リンクを移さない")
        t.settle(0.4)
        eq([os.readlink(f"{trash}/files/{n}") for n in ("broken", "link")], ["../nowhere", "a.txt"])
        with open(far + "/b", "w") as f:
            f.write("b")
        time.sleep(2)
        t.key("Control_L", "a")
        t.key("F2")
        wait(lambda: app_window(t, "dialog"), "名前を尋ねない")
        t.settle(0.3)
        t.key("Control_L", "c")
        t.key("Control_L", "v")
        t.key("Control_L", "a")
        t.key("Control_L", "c")                         # 閉じた後も貼り付けられる
        t.key("Escape")
        wait(lambda: not app_window(t, "dialog"), "閉じない")
        eq(clipboard(t), "b")
        t.key("F2")
        wait(lambda: app_window(t, "dialog"), "名前を尋ねない")
        win = app_window(t, "files")
        a = t.d.intern_atom
        win.send_event(event.ClientMessage(window=win, client_type=a("WM_PROTOCOLS"),
                                           data=(32, [a("WM_DELETE_WINDOW"), 0, 0, 0, 0])))
        wait(lambda: not app_windows(t, "files") and not app_window(t, "dialog"), "閉じない")


@test()
def drives_app(t):
    """ドライブトレイ: 差してあるものを並べ、取り出せる"""
    with tempfile.TemporaryDirectory() as tmp:
        file_home(t, tmp)
        with open(tmp + "/mounts", "w") as f:
            f.write("1 0 8:1 / / rw - ext4 /dev/sda1 rw\n"
                    "2 1 8:17 / /media/u/MY\\040USB rw shared:1 - vfat /dev/sdb1 rw\n"
                    "3 1 0:5 / /proc rw - proc proc rw\n4 1 0:6 / /mnt/nas rw - nfs nas:/x rw\n")
        win = open_app(t, "drives")                     # ごみ箱、ホーム、システム、MY USB、nas

        def names(row):
            t.move(0, 0)
            t.settle(0.1)
            t.grab()
            x, y, _, _ = t.frame(win)
            return [i for i in range(4) if any(t.px(x + 1 + 80 * i + a, y + 22 + 27 + 56 * row + 34 + b) == K
                                               for a in range(4, 76) for b in range(12))]
        eq((names(0), names(1)), ([0, 1, 2, 3], [0]))
        file_menu(t, item_at(t, win, 3), 1)             # 取り出す
        wait(lambda: os.path.exists(tmp + "/udisksctl.log"), "取り出さない")
        with open(tmp + "/udisksctl.log") as f:
            eq(f.read().split(), ["unmount", "--no-user-interaction", "-b", "/dev/sdb1"])
        with open(tmp + "/mounts", "w") as f:           # 同じ名前の別のものに差し替えた
            f.write("1 0 8:1 / / rw - ext4 /dev/sda1 rw\n"
                    "2 1 8:33 / /media/u/MY\\040USB rw shared:1 - vfat /dev/sdc1 rw\n4 1 0:6 / /mnt/nas rw - nfs nas:/x rw\n")
        time.sleep(1.5)
        os.remove(tmp + "/udisksctl.log")
        file_menu(t, item_at(t, win, 3), 1)
        wait(lambda: os.path.exists(tmp + "/udisksctl.log"), "取り出さない")
        t.settle(0.2)
        with open(tmp + "/udisksctl.log") as f:
            eq(f.read().split()[-1], "/dev/sdc1")
        with open(tmp + "/mounts", "w") as f:
            f.write("")
        time.sleep(1.5)
        eq((names(0), names(1)), ([0, 1, 2], []))
        t.click(*item_at(t, win, 1))
        t.key("Return")
        wait(lambda: app_window(t, "files"), "ホームが開かない")


@test(1, 2)
def desktop_shortcuts(t):
    """左端の下にあるホームとごみ箱は、続けて 2 回押すと開く。ウィンドウの後ろになる"""
    s = t.s
    with tempfile.TemporaryDirectory() as tmp:
        file_home(t, tmp)
        stop_wm(t)
        t.start_wm()
        for y, name in ((512 - 90 + 15, "files"), (512 - 45 + 15, "trash")):
            t.move(20 * s, y * s)
            t.settle(0.1)
            t.press()
            t.release()
            time.sleep(0.7)
            t.press()
            t.release()
            t.settle(0.4)
            assert not app_window(t, name), "1 回で開いた"
            time.sleep(0.4)
            for _ in range(2):
                t.press()
                t.release()
            wait(lambda: app_window(t, name), f"{name} が開かない")
        win = t.window(200 * s, 100 * s, "w", pos=(0, 380 * s))
        t.settle(0.2)
        x, y, w, h = t.frame(win)
        change_state(t, win, 1, *MAX)
        t.grab()
        eq(t.px(20 * s, (512 - 90 + 15) * s), t.px(400 * s, 300 * s))


@test(1, 2)
def edit_app(t):
    """文書編集: 入力、選択、取り消し、保存、文字コード"""
    s = t.s
    with tempfile.TemporaryDirectory() as tmp:
        file_home(t, tmp)
        name = tmp + "/home/メモ.txt"
        with open(name, "wb") as f:
            f.write("日本\r\nab\r\n".encode("cp932"))
        os.chmod(name, 0o600)
        t.run(t.wm_path, "-scale", str(s), "-app", "edit", name)
        wait(lambda: app_window(t, "edit"), "開かない")
        t.settle(0.4)
        win = app_window(t, "edit")
        title = t.d.intern_atom("_NET_WM_NAME")
        eq(win.get_full_text_property(title), "文書編集 メモ.txt")
        x, y, w, h = t.frame(win)
        eq((w, h), (570 * s, (233 + 41) * s))
        x, y = x + s, y + 22 * s

        def saved():
            t.key("Control_L", "s")
            t.settle(0.4)
            with open(name, "rb") as f:
                return f.read()
        t.key("Down")
        t.key("End")
        for k in ("c", "Return", "d"):
            t.key(k)
        eq(saved(), "日本\r\nabc\r\nd\r\n".encode("cp932"))        # 文字コードと改行は変えない
        eq(os.stat(name).st_mode & 0o777, 0o600)
        eq([n for n in os.listdir(tmp + "/home") if n.startswith("メモ")], ["メモ.txt"])
        own_clipboard(t, b"a\xffb", "UTF8_STRING")                   # 正しくない UTF-8 は入れない
        t.key("Control_L", "v")
        dialog_button(t, 0)
        eq(saved(), "日本\r\nabc\r\nd\r\n".encode("cp932"))
        for _ in range(3):
            t.key("Control_L", "z")
        eq(saved(), "日本\r\nab\r\n".encode("cp932"))
        for _ in range(3):
            t.key("Control_L", "y")
        eq(saved(), "日本\r\nabc\r\nd\r\n".encode("cp932"))
        t.click(x + (6 + 13) * s, y + 32 * s)                      # 「本」の前。幅は 12
        t.key("BackSpace")
        eq(saved(), "本\r\nabc\r\nd\r\n".encode("cp932"))
        t.key("Control_L", "a")
        t.key("Control_L", "c")
        eq(clipboard(t), "本\nabc\nd\n")
        t.move(x + 6 * s, y + 46 * s)                               # なぞって「ab」を選び、切り取って末尾に貼る
        t.press()
        t.move(x + (6 + 12) * s, y + 46 * s)
        t.settle(0.1)
        t.release()
        t.key("Control_L", "x")
        t.key("Control_L", "End")
        t.key("Control_L", "v")
        eq(saved(), "本\r\nc\r\nd\r\nab".encode("cp932"))
        own_clipboard(t, "é".encode(), "UTF8_STRING")
        t.key("Control_L", "v")
        t.key("Control_L", "s")                                     # シフト JIS にない文字
        wait(lambda: app_window(t, "dialog"), "保存できないと知らせない")
        t.settle(0.3)
        t.key("Return")
        t.settle(0.3)
        with open(name, "rb") as f:
            eq(f.read(), "本\r\nc\r\nd\r\nab".encode("cp932"))
        t.key("Alt_L", "F4")                                      # 保存していないので尋ねる
        dialog_button(t, 0)                                         # 取消
        assert app_window(t, "edit"), "取り消したのに閉じた"
        t.key("Control_L", "z")
        t.key("Alt_L", "F4")
        wait(lambda: not app_window(t, "edit"), "閉じない")


@test()
def edit_files(t):
    """文書編集: 新しい文書、別名保存、書き換えの衝突、開けないもの、検索"""
    with tempfile.TemporaryDirectory() as tmp:
        file_home(t, tmp)
        home = tmp + "/home"
        t.press_menu(22, 45, MACHINE["文書編集"])
        wait(lambda: app_window(t, "edit"), "開かない")
        t.settle(0.4)
        win = app_window(t, "edit")

        def answer(text=None, key="Return"):
            wait(lambda: app_window(t, "dialog"), "ダイアログが開かない")
            t.settle(0.3)
            if text is not None:
                t.key("Control_L", "a")
                for c in text:
                    t.key({"/": "slash", ".": "period"}.get(c, c))
            t.key(key)
            wait(lambda: not app_window(t, "dialog"), "ダイアログが閉じない")
            t.settle(0.3)
        for k in ("a", "b", "space", "a", "b"):
            t.key(k)
        t.key("Control_L", "s")                                     # 名前がないので尋ねる
        answer("new.txt")
        new = [os.path.join(a, "new.txt") for a in (home, os.getcwd()) if os.path.exists(os.path.join(a, "new.txt"))]
        eq(len(new), 1)
        with open(new[0]) as f:
            eq(f.read(), "ab ab")
        with open(new[0], "w") as f:
            f.write("other")
        os.utime(new[0], (1, 1))
        t.key("c")
        t.key("Control_L", "s")                                     # ほかで書き換えられた
        dialog_button(t, 0)
        with open(new[0]) as f:
            eq(f.read(), "other")
        t.key("Control_L", "Home")
        t.key("Control_L", "f")
        answer("ab")
        t.key("F3")                                                 # 2 つ目を x に替える
        t.key("x")
        t.key("Control_L", "a")
        t.key("Control_L", "c")
        eq(clipboard(t), "ab xc")
        t.key("Control_L", "Shift_L", "s")                          # 別名保存で同じ名前にしても、書き換えに気付く
        dialog_button(t, 1)
        dialog_button(t, 0)
        with open(new[0]) as f:
            eq(f.read(), "other")
        os.unlink(new[0])
        win.kill_client()
        with open(home + "/mixed", "wb") as f:                      # 改行が混ざっている、書き込み禁止のファイル
            f.write(b"a\r\nb\nc\n")
        os.chmod(home + "/mixed", 0o444)
        t.run(t.wm_path, "-scale", "1", "-app", "edit", home + "/mixed")
        wait(lambda: app_window(t, "edit"), "開かない")
        t.settle(0.4)
        t.key("x")
        t.key("Control_L", "s")
        if os.getuid():                                             # root は、いつでも書ける
            answer()
        t.settle(0.3)
        with open(home + "/mixed", "rb") as f:
            eq(f.read(), b"xa\r\nb\nc\n")
        os.chmod(home + "/mixed", 0o644)
        for k in "axv":                                             # 切り取って戻しても、改行は変わらない
            t.key("Control_L", k)
            t.settle(0.2)
        t.key("Control_L", "s")
        t.settle(0.2)
        dialog_button(t, 1)                                         # 許可を変えたので、書き換えられたかもしれないと尋ねる
        with open(home + "/mixed", "rb") as f:
            eq(f.read(), b"xa\r\nb\nc\n")
        if not os.getuid():                                         # setgid の付いたフォルダでも、グループを変えない
            os.mkdir(home + "/team")
            os.chown(home + "/team", 0, 100)
            os.chmod(home + "/team", 0o2775)
            with open(home + "/team/mine", "w") as f:
                f.write("m")
            os.chown(home + "/team/mine", 0, 0)
            os.chmod(home + "/team/mine", 0o640)
            acl = struct.pack("<I" + "HHI" * 5, 2, 1, 6, 0xffffffff, 2, 4, 1234, 4, 0, 0xffffffff, 16, 4, 0xffffffff, 32, 0, 0xffffffff)
            os.setxattr(home + "/team/mine", "system.posix_acl_access", acl)    # 1234 番の利用者だけが読める。グループは読めない
            t.run(t.wm_path, "-scale", "1", "-app", "edit", home + "/team/mine")
            wait(lambda: len(app_windows(t, "edit")) == 2, "開かない")
            t.settle(0.4)
            t.key("x")
            t.key("Control_L", "s")
            t.settle(0.4)
            with open(home + "/team/mine") as f:
                eq(f.read(), "xm")
            eq(os.getxattr(home + "/team/mine", "system.posix_acl_access"), acl)
            st = os.stat(home + "/team/mine")
            eq((st.st_gid, st.st_mode & 0o7777), (0, 0o640))
            t.key("Alt_L", "F4")
            wait(lambda: len(app_windows(t, "edit")) == 1, "閉じない")
        os.mkdir(home + "/kept")                                    # まだない場所を指すリンクは、リンクのまま残す
        os.symlink("kept/new", home + "/pointer")
        os.setxattr(home + "/kept", "system.posix_acl_default",     # 新しい文書も、フォルダの既定の許可に従う
                    struct.pack("<I" + "HHI" * 3, 2, 1, 7, 0xffffffff, 4, 0, 0xffffffff, 32, 0, 0xffffffff))
        t.run(t.wm_path, "-scale", "1", "-app", "edit", home + "/pointer")
        wait(lambda: len(app_windows(t, "edit")) == 2, "開かない")
        t.settle(0.4)
        t.key("x")
        t.key("Control_L", "s")
        wait(lambda: os.path.exists(home + "/kept/new"), "保存しない")
        t.settle(0.3)
        with open(home + "/kept/new") as f:
            eq((os.readlink(home + "/pointer"), f.read()), ("kept/new", "x"))
        eq(os.stat(home + "/kept/new").st_mode & 0o777, 0o600)
        t.key("Alt_L", "F4")
        wait(lambda: len(app_windows(t, "edit")) == 1, "閉じない")
        os.mkfifo("fifo")                                           # 名前つきパイプを、ファイルに置き換えない
        t.key("Control_L", "Shift_L", "s")
        wait(lambda: app_window(t, "dialog"), "ダイアログが開かない")
        t.settle(0.3)
        t.key("Control_L", "a")
        for c in "fifo":
            t.key(c)
        dialog_button(t, 1)
        dialog_button(t, 1)                                         # 上書き
        answer()                                                    # 「ふつうのファイルではない」
        assert stat.S_ISFIFO(os.stat("fifo").st_mode), "置き換えた"
        os.unlink("fifo")
        app_window(t, "edit").kill_client()
        t.settle(0.3)
        big = (b"a" * 1022 + b"\r\n") * 4096                        # ちょうど 4 M バイト。1 文字足すと、開けなくなる
        with open(home + "/big", "wb") as f:
            f.write(big)
        t.run(t.wm_path, "-scale", "1", "-app", "edit", home + "/big")
        wait(lambda: app_window(t, "edit"), "開かない")
        t.settle(1)
        t.key("x")
        t.key("Control_L", "s")
        answer()
        with open(home + "/big", "rb") as f:
            assert f.read() == big, "保存した"
        app_window(t, "edit").kill_client()
        t.settle(0.3)
        long = home + "/" + "n" * 255                               # 名前が長くても、別のファイルに書き終えてから置き換える
        with open(long, "w") as f:
            f.write("a")
        before = os.stat(long).st_ino
        t.run(t.wm_path, "-scale", "1", "-app", "edit", long)
        wait(lambda: app_window(t, "edit"), "開かない")
        t.settle(0.4)
        t.key("x")
        t.key("Control_L", "s")
        t.settle(0.4)
        with open(long) as f:
            eq(f.read(), "xa")
        assert os.stat(long).st_ino != before, "直接書いた"
        eq([n for n in os.listdir(home) if n.startswith(".sxw")], [])
        app_window(t, "edit").kill_client()
        t.settle(0.3)
        kanji = ("あ" * 40 + "\n").encode("euc-jp") * 36000          # 3 M バイト弱。UTF-8 では 4 M バイトを超える
        with open(home + "/kanji", "wb") as f:
            f.write(kanji)
        with open(home + "/kana", "wb") as f:                       # EUC-JP なら「鏡」
            f.write("ｶﾀ".encode("cp932"))
        t.run(t.wm_path, "-scale", "1", "-app", "edit", home + "/kana")
        dialog_button(t, 1)                                         # シフト JIS
        t.key("End")
        t.key("x")
        t.key("Control_L", "s")
        t.settle(0.4)
        with open(home + "/kana", "rb") as f:
            eq(f.read(), "ｶﾀx".encode("cp932"))
        st = os.stat(home + "/kana")
        with open(home + "/kana2", "wb") as f:                      # 更新日時が同じものに替わっても気付く
            f.write(b"abc")
        os.utime(home + "/kana2", ns=(st.st_atime_ns, st.st_mtime_ns))
        os.rename(home + "/kana2", home + "/kana")
        t.key("y")
        t.key("Control_L", "s")
        dialog_button(t, 0)                                         # 取消
        with open(home + "/kana", "rb") as f:
            eq(f.read(), b"abc")
        t.key("Control_L", "s")
        wait(lambda: app_window(t, "dialog"), "確かめない")
        with open(home + "/kana", "w") as f:                        # 尋ねている間に、また書き換わる
            f.write("later")
        dialog_button(t, 1)
        answer()
        with open(home + "/kana", "rb") as f:
            eq(f.read(), b"later")
        app_window(t, "edit").kill_client()
        t.settle(0.3)
        t.run(t.wm_path, "-scale", "1", "-app", "edit", home + "/kanji")
        dialog_button(t, 3)                                         # EUC-JP
        t.settle(1)
        t.key("x")
        t.key("Control_L", "s")
        wait(lambda: os.path.getsize(home + "/kanji") == len(kanji) + 1, "書き足せない")
        app_window(t, "edit").kill_client()
        t.settle(0.3)
        with open(home + "/bin", "wb") as f:
            f.write(b"a\0b")
        t.run(t.wm_path, "-scale", "1", "-app", "edit", home + "/bin")
        wait(lambda: app_window(t, "dialog"), "開けないと知らせない")


CONSOLE_CHILD = r"""
import os, sys, tty, time
tty.setraw(0)
d = os.path.dirname(sys.argv[0])
n = 0
while True:                                             # 1 回分ずつ、in.N を画面に出し、届いた文字を out に足す
    if os.path.exists(f"{d}/in.{n}"):
        with open(f"{d}/in.{n}", "rb") as f:
            os.write(1, f.read())
        n += 1
        open(f"{d}/done.{n}", "w").close()
    r = __import__("select").select([0], [], [], 0.02)[0]
    if r:
        with open(d + "/out", "ab") as f:
            f.write(os.read(0, 4096))
"""


class Console:
    """中で動くプログラムを台本どおりに動かす"""
    def __init__(self, t, tmp):
        self.t, self.tmp, self.n = t, tmp, 0
        t.env_old = t.env()
        t.env = lambda: dict(t.env_old, LANG="C.UTF-8", LC_ALL="C.UTF-8", HOME=tmp, SHELL="/bin/sh")
        with open(tmp + "/child.py", "w") as f:
            f.write(CONSOLE_CHILD)
        t.run(t.wm_path, "-scale", str(t.s), "-app", "console", f"exec python3 {tmp}/child.py")
        wait(lambda: app_window(t, "console"), "開かない")
        self.win = app_window(t, "console")
        t.settle(0.5)
        self.place()

    def place(self):
        x, y, _, _ = self.t.frame(self.win)
        self.x, self.y = x + 5 * self.t.s, y + 26 * self.t.s

    def show(self, data):
        with open(f"{self.tmp}/tmp", "wb") as f:
            f.write(data if isinstance(data, bytes) else data.encode())
        os.rename(self.tmp + "/tmp", f"{self.tmp}/in.{self.n}")
        self.n += 1
        wait(lambda: os.path.exists(f"{self.tmp}/done.{self.n}"), "動いていない")
        self.t.settle(0.2)

    def typed(self):
        time.sleep(0.2)
        try:
            with open(self.tmp + "/out", "rb") as f:
                data = f.read()
            os.unlink(self.tmp + "/out")
            return data
        except FileNotFoundError:
            return b""

    def text(self, rows=24, cols=80):
        """画面をなぞって選び、コピーした文字列"""
        t = self.t
        t.move(self.x + 1, self.y + 3 * t.s)
        t.press()
        t.move(self.x + 100, self.y + 60)
        t.move(self.x + (cols * 6 + 2) * t.s, self.y + ((rows - 1) * 14 + 3) * t.s)
        t.settle(0.1)
        t.release()
        t.key("Control_L", "Shift_L", "c")
        time.sleep(0.45)
        t.settle(0.1)
        return clipboard(t).rstrip("\n").split("\n")


@test(1, 2)
def console_app(t):
    """コンソール: 文字と制御の並び"""
    s = t.s
    with tempfile.TemporaryDirectory() as tmp:
        c = Console(t, tmp)
        eq(t.frame(c.win)[2:], ((8 + 480 + 18 + 2) * s, (8 + 24 * 14 + 41) * s))
        c.show("abc\r\n日本語x\r\n\t8")
        eq(c.text(), ["abc", "日本語x", "        8"])
        c.show("\033[2J\033[H\033[7mab\033[m c")                 # 反転は W で書いた K の地
        t.move(0, 0)
        t.settle(0.1)
        t.grab()
        eq(t.px(c.x, c.y), K)
        eq(t.px(c.x + 13 * s, c.y), L)
        eq(t.px(c.x + (4 * 6 + 5) * s, c.y + 13 * s), K)            # カーソル (フォーカスがあるので塗りつぶす)
        for data, want in (
                ("a" * 79 + " 日b", ["a" * 79 + " 日b"]),              # 右端に書いた空白は残す
                ("a" * 79 + "日b", ["a" * 79 + "日b"]),               # 折り返した行は、つないでコピーする
                ("a" * 80 + "\r\nb", ["a" * 80, "b"]),
                ("12345\033[3D\033[2P", ["125"]),
                ("12345\033[3D\033[2@", ["12  345"]),
                ("12345\033[3D\033[2X", ["12  5"]),
                ("日本\033[2G\033[K", [""]),                        # 全角の右半分から消すと、左も消える
                ("日本\033[1Gx", ["x 本"]),
                ("1\r\n2\r\n3\033[2;1H\033[L", ["1", "", "2", "3"]),
                ("1\r\n2\r\n3\033[1;1H\033[M", ["2", "3"]),
                ("1\r\n2\r\n3\r\n4\033[2;3r\033[3;1H\nx", ["1", "3", "x", "4"]),
                ("1\r\n2\r\n3\033[1;2r\033[1;1H\033M0", ["0", "1", "3"]),
                ("\033(0lqk\033(B", ["┌─┐"]),
                ("x\0337\033[5;5Hy\0338z", ["xz", "", "", "", "    y"]),
                ("main\033[?1049h\033[Hother\033[?1049l", ["main"]),
                ("a\033]0;題名\007b\033Pzzz\033\\c\033[?2026h\033[>4;1md", ["abcd"]),
                (b"\xe3\x81a\xff\xe6\x97\xa5", ["\ufffda\ufffd日"]),
                ("ab\033[3b", ["abbbb"])):
            c.show(b"\033[r\033[2J\033[H" + (data if isinstance(data, bytes) else data.encode()))
            eq(c.text(), want)
        eq(c.win.get_full_text_property(t.d.intern_atom("_NET_WM_NAME")), "題名")
        c.typed()
        c.show("\033[2J\033[3;4H\033[6n\033[5n\033[c")
        eq(c.typed(), b"\033[3;4R\033[0n\033[?6c")
        t.move(300 * s, 300 * s)
        for k in (("a",), ("Return",), ("BackSpace",), ("Up",), ("Control_L", "c"), ("Alt_L", "x"), ("Control_L", "Left"),
                  ("F1",), ("F5",), ("Delete",), ("Shift_L", "Tab")):
            t.key(*k)
        eq(c.typed(), b"a\r\x7f\033[A\x03\033x\033[1;5D\033OP\033[15~\033[3~\033[Z")
        c.show("\033[?1h\033[?2004h")
        t.key("Up")
        own_clipboard(t, "一\n\033\u009bx".encode(), "UTF8_STRING")
        t.key("Control_L", "Shift_L", "v")
        eq(c.typed(), "\033OA\033[200~一\rx\033[201~".encode())
        c.show("\033[?1000h\033[?1006h")
        t.click(c.x + 9 * s, c.y + 20 * s)
        eq(c.typed(), b"\033[<0;2;2M\033[<0;2;2m")
        t.click(c.x + 9 * s, c.y + 20 * s, 4)
        eq(c.typed()[:10], b"\033[<64;2;2M")


@test(1, 2)
def console_symbols(t):
    """コンソール: 東雲フォントにない記号とブロック"""
    s = t.s
    with tempfile.TemporaryDirectory() as tmp:
        c = Console(t, tmp)
        symbols = "›⎿⏵⏸⏺◉☐☒⚠✓✔✗✢✳✶✻✽❯‾↩↪∙⋯⧉◐◑◒◓"
        c.show("\033[?25l\033[2J\033[H☃" + symbols + "\r\n▛▗▔▕╌╎⠁⣿⠀→—")
        t.move(0, 0)
        t.settle(0.1)
        t.grab()

        def cell(row, col):
            return ["".join(".#"[t.px(c.x + (col * 6 + i) * s, c.y + (row * 14 + j) * s) == K] for i in range(6))
                    for j in range(14)]
        seen = [cell(0, i) for i in range(len(symbols) + 1)]    # 先頭の ☃ はフォントになく、〓 になる
        for i, ch in enumerate(symbols, 1):
            assert any("#" in r for r in seen[i]) and seen[i] not in seen[:i], ch
        eq(cell(1, 0), ["######"] * 7 + ["###..."] * 7)
        eq(cell(1, 1), ["......"] * 7 + ["...###"] * 7)
        eq(cell(1, 2), ["######"] + ["......"] * 13)
        eq(cell(1, 3), [".....#"] * 14)
        eq(cell(1, 4), ["......"] * 6 + ["##.##."] + ["......"] * 7)
        eq(cell(1, 5), (["..#..."] * 6 + ["......"]) * 2)
        eq(cell(1, 6), ["......"] + [".##..."] * 2 + ["......"] * 11)
        eq(cell(1, 7), ["......"] + [".##.##", ".##.##", "......"] * 4 + ["......"])
        eq(cell(1, 8), ["......"] * 14)
        eq(cell(1, 9), ["......"] * 4 + ["..#...", "...#..", "#####.", "...#..", "..#..."] + ["......"] * 5)   # 半角の絵
        eq(cell(1, 10), ["......"] * 6 + ["######"] + ["......"] * 7)


@test()
def console_history(t):
    """コンソール: さかのぼる、大きさの変更、終わり方"""
    with tempfile.TemporaryDirectory() as tmp:
        c = Console(t, tmp)
        c.show("".join(f"{i}\r\n" for i in range(2000)))
        t.key("Shift_L", "Prior")
        t.settle(0.2)
        top = c.text()[0]
        c.show("".join(f"{i}\r\n" for i in range(2000, 2100)))      # 初めてあふれたときも、見ている行は動かない
        eq(c.text()[0], top)
        t.key("x")
        c.show("".join(f"{i}\r\n" for i in range(2100, 2500)))
        eq(c.text()[0], "2477")
        c.show("\033[?1000h")                                       # マウスを使うアプリでも、Shift とホイールでさかのぼれる
        shift = t.d.keysym_to_keycode(XK.string_to_keysym("Shift_L"))
        xtest.fake_input(t.d, X.KeyPress, shift)
        t.click(c.x + 9 * t.s, c.y + 20 * t.s, 4)
        xtest.fake_input(t.d, X.KeyRelease, shift)
        t.settle(0.2)
        eq(c.typed(), b"x")                                         # アプリには届かない
        c.show("\033[?1000l")
        eq(c.text()[0], "2474")
        t.key("x")
        eq(c.typed(), b"x")
        t.key("Shift_L", "Prior")
        t.settle(0.2)
        eq(c.text()[0], "2454")
        c.show("new\r\n")                                         # 見ている行は動かない
        eq(c.text()[0], "2454")
        t.key("x")                                                  # 何か打つと、一番下に戻る
        eq(c.text()[-1], "new")
        c.win.configure(width=8 + 40 * 6 + 18, height=8 + 10 * 14)
        t.settle(0.5)
        c.place()
        eq(c.text(10, 40), [str(i) for i in range(2492, 2500)] + ["new"])
        c.show("b" * 45 + "\r\n")                                  # 折り返した行は、幅を広げても、間に空白を入れずに写す
        c.win.configure(width=8 + 60 * 6 + 18, height=8 + 10 * 14)
        t.settle(0.5)
        c.place()
        assert "b" * 45 in c.text(10, 60), c.text(10, 60)
        c.win.configure(width=8 + 80 * 6 + 18, height=8 + 10 * 14)
        t.settle(0.5)
        c.place()
        c.show("a" * 60 + "\r\n" + "\r\n" * 10)                    # 履歴にある長い行は、幅を縮めると右側が見えない
        c.win.configure(width=8 + 40 * 6 + 18, height=8 + 10 * 14)
        t.settle(0.5)
        c.place()
        t.key("Shift_L", "Prior")
        t.settle(0.2)
        assert "a" * 40 in c.text(10, 40), c.text(10, 40)
        t.key("x")

        def widen(n):
            c.win.configure(width=8 + n * 6 + 18, height=8 + 10 * 14)
            t.settle(0.5)
            c.place()
        long = "".join(chr(97 + i % 26) for i in range(70))
        widen(80)                                                   # 縮めてから広げると、右側がまた見える
        c.show("\033[2J\033[H" + long + "\r\n" + "日" * 30 + "\r\n" + long + "\r\n" + long + "\r\n" + long + "\r\n" + "z" * 90 + "\r\n")
        widen(41)
        eq(c.text(10, 41)[:2], [long[:41], "日" * 20])
        c.show("\033[3;5H\033[K\033[4;1H" + "0" * 45 + "\033[7;1H" + "9" * 45)      # 消した行と上書きした行には、前の右側が残らない
        eq(c.text(10, 41)[2:4], ["abcd", "0" * 45 + long[4:41]])
        widen(80)
        eq(c.text(10, 80)[:5], [long, "日" * 30, "abcd", "0" * 45 + long[4:], "z" * 80 + "9" * 45])
        widen(40)
        c.show("\033[2J\033[H\033[999;999H\033[6n")
        eq(c.typed()[-8:], b"\033[10;40R")
        t.key("Alt_L", "F4")
        wait(lambda: not app_window(t, "console"), "閉じない")
        t.run(t.wm_path, "-scale", "1", "-app", "console", "exit 3")   # 中のプログラムが終わると閉じる
        time.sleep(1)
        assert not app_window(t, "console"), "残っている"
        t.run(t.wm_path, "-scale", "1", "-app", "console", "sleep 100 & sleep 1; exit")     # 端末を開いたままのものが残る
        wait(lambda: app_window(t, "console"), "開かない")
        wait(lambda: not app_window(t, "console"), "閉じない")
        # 正しくない並びをたくさん受けても落ちない
        c = Console(t, tmp + "/") if os.system(f"rm -f {tmp}/in.* {tmp}/done.* {tmp}/out") == 0 else None
        rnd = __import__("random").Random(1)
        parts = ["\033[", "\033]", "\033P", "\033", ";", "?", "1", "9", "99999999999", "日", "a", "\n", "\r", "\b", "\t",
                 "\033[?1049h", "\033[?1049l", "\033[3;9r", "\033[4h", "\033[?6h", "\033[?7l", "\033c", "\033M",
                 *(f"\033[{n}{f}" for f in "@ABCDEFGHIJKLMPSTXZ`abcdefghlmnrsu" for n in ("", "0", "3", "77", "5;200"))]
        for _ in range(8):
            c.show("".join(rnd.choice(parts) for _ in range(20000)))
            c.win.configure(width=8 + rnd.randrange(20, 90) * 6 + 18, height=8 + rnd.randrange(8, 30) * 14)
            t.settle(0.2)
        assert app_window(t, "console"), "落ちた"


@test(1, 2)
def panel_app(t):
    """コントロールパネル: 最初に見つかった設定アプリを開く。なければ知らせる"""
    s = t.s
    with tempfile.TemporaryDirectory() as tmp:
        file_home(t, tmp)
        with open(tmp + "/xfce4-mouse-settings", "w") as f:
            f.write(f"#!/bin/sh\necho > {tmp}/mouse\n")
        os.chmod(tmp + "/xfce4-mouse-settings", 0o755)
        old = t.env()
        t.env = lambda: dict(old, PATH=f"{tmp}:{FAKE_BIN}", XDG_CONFIG_HOME=tmp + "/conf")
        win = open_app(t, "panel")
        x, y, w, h = t.frame(win)
        eq((w, h), (296 * s, (116 + 23) * s))
        x, y = x + s, y + 22 * s

        def press(i):
            t.click(x + (12 + 46 * (i % 6) + 19) * s, y + (10 + 42 * (i // 6) + 18) * s)
        press(2)
        wait(lambda: os.path.exists(tmp + "/mouse"), "マウスの設定が開かない")
        press(4)                                        # 音。入っていない
        wait(lambda: app_window(t, "dialog"), "入っていないと知らせない")
        t.settle(0.3)
        t.key("Return")
        wait(lambda: not app_window(t, "dialog"), "ダイアログが閉じない")
        press(10)
        wait(lambda: app_window(t, "startscreen"), "スタート画面設定が開かない")
        t.settle(0.3)
        t.key("Escape")
        t.settle(0.3)
        press(11)
        wait(lambda: app_window(t, "edit"), "設定ファイルが開かない")
        t.settle(0.3)
        t.key("a")
        t.key("Control_L", "s")
        wait(lambda: os.path.exists(tmp + "/conf/s-x-window/config"), "設定ファイルを保存できない")


@test(1, 2)
def iconmnt_app(t):
    """アイコンメンテ: 拡張子の絵とコマンドを決めると、ファイル窓に出る"""
    s = t.s
    with tempfile.TemporaryDirectory() as tmp:
        file_home(t, tmp)
        old = t.env()
        t.env = lambda: dict(old, XDG_CONFIG_HOME=tmp + "/conf")
        with open(tmp + "/open", "w") as f:
            f.write(f'#!/bin/sh\nprintf "%s|" "$@" > {tmp}/opened.new; mv {tmp}/opened.new {tmp}/opened\n')
        os.chmod(tmp + "/open", 0o755)
        files = open_app(t, "files")
        fx, fy = item_at(t, files, 1)                   # b c.txt。中央は書類の絵の W
        t.move(0, 0)
        t.grab()
        eq(t.px(fx, fy), W)
        t.key("Escape")
        win = open_app(t, "iconmnt")
        x, y, w, h = t.frame(win)
        eq((w, h), (390 * s, (272 + 23) * s))
        x, y = x + s, y + 22 * s
        icon = tmp + "/conf/s-x-window/icons/txt"

        def rows():
            with open(icon) as f:
                return f.read().splitlines()
        for k in ("period", "T", "x", "t", "Return", "o", "p", "e", "n", "space", "minus", "v"):
            t.key(k)
        t.click(x + (12 + 23 * 6 + 3) * s, y + (60 + 15 * 6 + 3) * s)       # 中央の 1 ドットを K にする
        t.click(x + 338 * s, y + 99 * s)                                    # 緑
        t.drag(x + 15 * s, y + 63 * s, x + (12 + 44 * 6 + 3) * s, y + 63 * s)
        t.click(x + 40 * s, y + 257 * s)                                    # 登録
        wait(lambda: os.path.exists(icon), "登録しない")
        got = rows()
        eq((got[0], len(got), {len(r) for r in got[1:]}), ("exec open -v", 31, {45}))
        eq(got[16][23], "K")
        eq(got[1], "G" * 45)
        t.click(x + 338 * s, y + 219 * s)                                   # 登録した後で「1 つ戻す」を押すと、登録したものと違う
        t.key("Escape")
        wait(lambda: app_window(t, "dialog"), "捨ててよいか確かめない")
        t.settle(0.3)
        t.key("Return")
        wait(lambda: not app_window(t, "iconmnt"), "閉じない")
        os.chmod(tmp + "/home/b c.txt", 0o755)                              # 実行できるファイルでも、決めた絵とコマンドを使う
        files = open_app(t, "files")
        fx, fy = item_at(t, files, 1)
        t.move(0, 0)
        t.grab()
        eq(t.px(fx, fy), K)
        t.click(fx, fy)
        t.key("Return")
        wait(lambda: os.path.exists(tmp + "/opened"), "決めたコマンドで開かない")
        with open(tmp + "/opened") as f:
            eq(f.read(), f"-v|{tmp}/home/b c.txt|")
        t.key("Escape")
        for cmd, dialog in (("cd / && open -w", False), ("nonexistent-command", True)):     # 組み込みのコマンドも使える
            with open(icon, "w") as f:
                f.write("\n".join(["exec " + cmd, *got[1:]]) + "\n")
            os.unlink(tmp + "/opened") if os.path.exists(tmp + "/opened") else None
            files = open_app(t, "files")
            t.click(*item_at(t, files, 1))
            t.key("Return")
            if dialog:
                wait(lambda: app_window(t, "dialog"), "見つからないと知らせない")
                t.settle(0.3)
                t.key("Return")
                t.settle(0.3)
            else:
                wait(lambda: os.path.exists(tmp + "/opened"), "組み込みのコマンドで開かない")
            app_window(t, "files").kill_client()
            wait(lambda: not app_window(t, "files"), "閉じない")
        win = open_app(t, "iconmnt")
        x, y, _, _ = t.frame(win)
        x, y = x + s, y + 22 * s
        t.click(x + 215 * s, y + 17 * s)                                    # ▶ で登録してあるものを出す
        t.settle(0.2)
        t.click(x + 100 * s, y + 257 * s)                                   # 削除。取り消せば残る
        dialog_button(t, 0)
        assert os.path.exists(icon), "確かめずに削除した"
        t.click(x + 100 * s, y + 257 * s)
        dialog_button(t, 1)
        wait(lambda: not os.path.exists(icon), "削除しない")


@test()
def unknown_app(t):
    p = subprocess.run([t.wm_path, "-app", "none"], env=t.env(), capture_output=True, text=True)
    eq((p.returncode, "none" in p.stderr), (2, True))


@test()
def restart_keeps_changed_hints(t):
    """最大化中にサイズの刻みが変わり、再起動してから元に戻しても、新しい刻みに合わせる"""
    win = t.window(200, 100, "w", pos=(100, 100))
    x, y, w, h = t.frame(win)
    t.move(x + w - 10, y + h - 10)
    t.double()
    win.set_wm_normal_hints(flags=Xutil.PResizeInc | Xutil.PBaseSize, width_inc=30, height_inc=30, base_width=0, base_height=0)
    t.settle()
    t.press_menu(22, 15, LOGO["再起動"])                   # 再起動
    time.sleep(0.7)
    x, y, w, h = t.frame(win)
    time.sleep(0.6)
    t.move(x + w - 10, y + h - 10)
    t.double()
    g = win.get_geometry()
    eq((g.width, g.height), (180, 90))


@test()
def restart_and_quit(t):
    win = t.window(200, 100, "r", pos=(300, 300))
    pid = t.wm.pid
    big = t.window(200, 100, "big", pos=(400, 200))
    big.set_wm_normal_hints(flags=Xutil.PMaxSize, max_width=600, max_height=400)
    t.move(400 + 192, 200 + 131)
    t.double()
    eq(t.frame(big), (0, 0, 602, 441))
    t.press_menu(22, 15, LOGO["再起動"])                   # 再起動
    time.sleep(0.7)
    eq((t.wm.poll(), t.wm.pid), (None, pid))
    eq(t.frame(win)[:2], (300, 300))
    eq(t.frame(big), (0, 0, 602, 441))
    t.move(592, 431)
    t.double()
    eq(t.frame(big), (400, 200, 202, 141))              # 広げる前の大きさに戻せる
    t.press_menu(22, 15, LOGO["終了"])                   # 終了
    logout(t)
    eq(t.wm.wait(10), 0)
    eq(win.query_tree().parent, t.root)


def power_session(t, tmp, config=None):
    """偽の systemctl と systemd-inhibit を置いて、WM を起動し直す"""
    t.wm.send_signal(signal.SIGTERM)
    t.wm.wait(10)
    for name, body in (("systemctl", f'echo "$*" >> {shlex.quote(tmp + "/log")}\n'),
                       ("systemd-inhibit", f'echo "$*" > {shlex.quote(tmp + "/inhibit")}\necho $$ > {shlex.quote(tmp + "/pid")}\n'
                                           'while [ "${1#--}" != "$1" ]; do shift; done\nexec "$@"\n')):
        with open(f"{tmp}/{name}", "w") as f:
            f.write("#!/bin/sh\n" + body)
        os.chmod(f"{tmp}/{name}", 0o755)
        runnable(f"{tmp}/{name}")
    t.wm_env = dict(t.env(), PATH=tmp + ":" + FAKE_BIN + ":/usr/bin:/bin")
    if config:
        with open(tmp + "/config", "w") as f:
            f.write(config)
        t.wm_args = ["-config", tmp + "/config"]
    t.start_wm()
    wait(lambda: os.path.exists(tmp + "/pid"), "logind の電源ボタンの処理を止めない")
    t.settle(0.3)  # pid を書いてから、止めたことを知らせる 1 行が届くまで


def power_end(t):
    t.wm_env, t.wm_args = None, []
    t.start_wm()


@test()
def power_key_and_quit_menu(t):
    """電源ボタンでスリープする。その間 logind に電源ボタンを処理させない。「終了」では終わり方を選ぶ"""
    with tempfile.TemporaryDirectory() as tmp:
        power_session(t, tmp)
        eq(open(tmp + "/inhibit").read().split()[0], "--what=handle-power-key")
        volume_key(t, XF86_POWER)
        wait(lambda: os.path.exists(tmp + "/log"), "電源ボタンでスリープしない")
        volume_key(t, XF86_POWER)                       # 復帰させた押下が届いても、続けてスリープしない
        time.sleep(2.1)
        xtest.fake_input(t.d, X.KeyPress, t.d.keysym_to_keycode(XF86_POWER))  # 離す前にスリープに入っても
        t.d.sync()
        wait(lambda: open(tmp + "/log").read() == "suspend\nsuspend\n", lambda: "続けて押した電源ボタンでスリープしない: " + repr(open(tmp + "/log").read()))
        other = display.Display(t.name)                 # 画面ロックがキーボードをグラブできる
        eq(other.screen().root.grab_keyboard(False, X.GrabModeAsync, X.GrabModeAsync, X.CurrentTime), X.GrabSuccess)
        other.close()
        xtest.fake_input(t.d, X.KeyRelease, t.d.keysym_to_keycode(XF86_POWER))
        t.d.sync()
        win = t.window(200, 100, "w", pos=(300, 300))
        x, y, _, _ = t.frame(win)
        t.move(x + 100, y + 10)
        t.press(1)                                      # タイトルバーをつかんだまま
        t.move(x + 140, y + 30)
        time.sleep(2.1)
        volume_key(t, XF86_POWER)
        wait(lambda: open(tmp + "/log").read().count("suspend") == 3, "ドラッグ中にスリープしない")
        other = display.Display(t.name)                 # 画面ロックがポインターもグラブできる
        eq(other.screen().root.grab_pointer(False, 0, X.GrabModeAsync, X.GrabModeAsync, X.NONE, X.NONE, X.CurrentTime), X.GrabSuccess)
        other.close()
        t.release(1)
        t.settle(0.3)
        t.press_menu(22, 15, LOGO["終了"])               # 終了
        t.settle(0.3)
        x, y, w, h = menu_rect(t)
        eq((x, y, h), (45 * t.s, 8 * t.s, (16 * 4 + 4) * t.s))  # スリープ、ログアウト、パソコンを再起動、電源を切る
        t.key("Down")
        t.key("Down")
        t.key("Down")
        t.key("Return")                                 # 電源を切る
        wait(lambda: open(tmp + "/log").read().endswith("poweroff\n"), "電源を切れない")
        eq(t.wm.poll(), None)
        t.press_menu(22, 15, LOGO["終了"])
        t.settle(0.3)
        t.key("Escape")                                 # 取り消す
        t.settle()
        eq(t.wm.poll(), None)
        pid = int(open(tmp + "/pid").read())
        t.press_menu(22, 15, LOGO["終了"])
        logout(t)
        eq(t.wm.wait(10), 0)
        wait(lambda: proc_state(pid) in (None, "Z"),  # 親が終わった後の子は、コンテナの PID 1 が回収しないとゾンビで残る
             lambda: f"終了しても logind の処理を止めたまま (状態 {proc_state(pid)})")
    power_end(t)


@test()
def power_key_without_suspend(t):
    """スリープに対応していない機械では、電源ボタンで画面をロックして消す。「終了」に「スリープ」を出さない"""
    with tempfile.TemporaryDirectory() as tmp:
        for name in ("loginctl", "xset"):
            with open(f"{tmp}/{name}", "w") as f:
                f.write(f'#!/bin/sh\necho "{name} $*" >> {shlex.quote(tmp + "/blank")}\n')
            os.chmod(f"{tmp}/{name}", 0o755)
            runnable(f"{tmp}/{name}")
        old = os.environ["SXW_POWER_STATE"]
        os.environ["SXW_POWER_STATE"] = "/dev/null"
        try:
            power_session(t, tmp)
            volume_key(t, XF86_POWER)
            wait(lambda: os.path.exists(tmp + "/blank") and open(tmp + "/blank").read() == "loginctl lock-session\nxset dpms force off\n",
                 "画面をロックして消さない")
            assert not os.path.exists(tmp + "/log"), "スリープしようとする"
            t.press_menu(22, 15, LOGO["終了"])
            t.settle(0.3)
            eq(menu_rect(t)[3], (16 * 3 + 4) * t.s)
            t.key("Escape")
            t.wm.send_signal(signal.SIGTERM)
            eq(t.wm.wait(10), 0)
        finally:
            os.environ["SXW_POWER_STATE"] = old
    power_end(t)


@test()
def power_key_in_menu(t):
    """メニューを開いている間も、電源ボタンでスリープする。キーボードをグラブされていても「終了」は選べる"""
    with tempfile.TemporaryDirectory() as tmp:
        power_session(t, tmp)
        t.press_menu(22, 15, LOGO["終了"])               # 終了
        t.settle(0.3)
        t.key("Return")                                 # スリープ
        wait(lambda: os.path.exists(tmp + "/log"), "メニューからスリープしない")
        volume_key(t, XF86_POWER)                       # 続けて押しても、重ねてスリープしない
        t.settle(0.3)
        eq(open(tmp + "/log").read(), "suspend\n")
        time.sleep(2.1)
        t.click(22, 15, 3)                              # 開いたままのメニュー
        t.settle()
        volume_key(t, XF86_POWER)
        wait(lambda: open(tmp + "/log").read() == "suspend\nsuspend\n", "メニューを開いている間はスリープしない")
        other = display.Display(t.name)                 # スリープの前にメニューを閉じ、画面ロックがグラブできるようにする
        eq(other.screen().root.grab_keyboard(False, X.GrabModeAsync, X.GrabModeAsync, X.CurrentTime), X.GrabSuccess)
        other.ungrab_keyboard(X.CurrentTime)
        eq(other.screen().root.grab_keyboard(False, X.GrabModeAsync, X.GrabModeAsync, X.CurrentTime), X.GrabSuccess)
        other.sync()
        t.press_menu(22, 15, LOGO["終了"])               # 終了
        t.settle(0.3)
        mx, my, _, _ = menu_rect(t)
        eq((mx, my), (45 * t.s, 8 * t.s))
        t.click(mx + 20, my + 16 + 10)                  # ログアウト
        eq(t.wm.wait(10), 0)
        other.close()
    power_end(t)


@test()
def power_key_while_switching(t):
    """Alt+Tab で切り替えている間も、電源ボタンでスリープする"""
    with tempfile.TemporaryDirectory() as tmp:
        power_session(t, tmp)
        t.window(200, 100, "a", pos=(100, 100))
        t.window(200, 100, "b", pos=(300, 300))
        alt = t.d.keysym_to_keycode(XK.string_to_keysym("Alt_L"))
        tab = t.d.keysym_to_keycode(XK.string_to_keysym("Tab"))
        xtest.fake_input(t.d, X.KeyPress, alt)
        xtest.fake_input(t.d, X.KeyPress, tab)
        xtest.fake_input(t.d, X.KeyRelease, tab)
        t.settle(0.3)
        volume_key(t, XF86_POWER)
        wait(lambda: os.path.exists(tmp + "/log"), "切り替えている間はスリープしない")
        xtest.fake_input(t.d, X.KeyRelease, alt)
        t.settle()
        time.sleep(2.1)
        shift = t.d.keysym_to_keycode(XK.string_to_keysym("Shift_L"))
        xtest.fake_input(t.d, X.KeyPress, shift)        # アプリにフォーカスがあるときの Shift+電源ボタン
        volume_key(t, XF86_POWER)
        xtest.fake_input(t.d, X.KeyRelease, shift)
        t.d.sync()
        wait(lambda: open(tmp + "/log").read() == "suspend\nsuspend\n", "修飾キーを押したままではスリープしない")
        t.wm.send_signal(signal.SIGTERM)
        t.wm.wait(10)
    power_end(t)


@test()
def power_key_partly_taken(t):
    """ほかのプログラムが Ctrl+電源ボタンと NumLock+電源ボタンをグラブしていても、Shift+電源ボタンと電源ボタンでスリープする"""
    other = display.Display(t.name)
    for mods in (X.ControlMask, X.Mod2Mask):            # Ctrl と NumLock の組み合わせを取られている
        other.screen().root.grab_key(other.keysym_to_keycode(XF86_POWER), mods, False, X.GrabModeAsync, X.GrabModeAsync)
    other.sync()
    with tempfile.TemporaryDirectory() as tmp:
        power_session(t, tmp)
        shift = t.d.keysym_to_keycode(XK.string_to_keysym("Shift_L"))
        xtest.fake_input(t.d, X.KeyPress, shift)
        volume_key(t, XF86_POWER)
        xtest.fake_input(t.d, X.KeyRelease, shift)
        t.d.sync()
        wait(lambda: os.path.exists(tmp + "/log"), "Shift+電源ボタンでスリープしない")
        t.click(22, 15, 3)                              # メニューでキーボードをグラブしていても
        t.settle()
        ctrl = t.d.keysym_to_keycode(XK.string_to_keysym("Control_L"))
        xtest.fake_input(t.d, X.KeyPress, ctrl)
        volume_key(t, XF86_POWER)                       # 譲った Ctrl+電源ボタンでは
        xtest.fake_input(t.d, X.KeyRelease, ctrl)
        t.settle(0.5)
        eq(open(tmp + "/log").read(), "suspend\n")     # スリープしない
        t.key("Escape")
        time.sleep(2.1)
        volume_key(t, XF86_POWER)                       # 修飾なしも受け取り、logind の処理を止めている
        wait(lambda: open(tmp + "/log").read() == "suspend\nsuspend\n", "電源ボタンでスリープしない")
        t.wm.send_signal(signal.SIGTERM)
        t.wm.wait(10)
    other.close()
    power_end(t)


@test()
def power_key_none_with_mods(t):
    """none を割り当てた修飾付きの電源ボタンは、メニューを開いている間もスリープしない"""
    with tempfile.TemporaryDirectory() as tmp:
        power_session(t, tmp, "bind Ctrl+XF86PowerOff none\n")
        t.click(22, 15, 3)                              # 開いたままのメニュー (キーボードをグラブしている)
        t.settle()
        ctrl = t.d.keysym_to_keycode(XK.string_to_keysym("Control_L"))
        xtest.fake_input(t.d, X.KeyPress, ctrl)
        volume_key(t, XF86_POWER)
        xtest.fake_input(t.d, X.KeyRelease, ctrl)
        t.settle(0.5)
        eq(os.path.exists(tmp + "/log"), False)
        t.key("Escape")
        t.wm.send_signal(signal.SIGTERM)
        t.wm.wait(10)
    power_end(t)


@test()
def power_key_before_inhibited(t):
    """logind が止めるのを認める前に押された電源ボタンは、logind に任せて、s-x-window では処理しない"""
    with tempfile.TemporaryDirectory() as tmp:
        t.wm.send_signal(signal.SIGTERM)
        t.wm.wait(10)
        with open(f"{tmp}/systemctl", "w") as f:
            f.write(f"#!/bin/sh\necho \"$*\" >> {shlex.quote(tmp + '/log')}\n")
        with open(f"{tmp}/systemd-inhibit", "w") as f:  # 認めるまでに 1 秒かかる
            f.write('#!/bin/sh\nwhile [ "${1#--}" != "$1" ]; do shift; done\n/bin/sleep 1\nPATH=$PATH:/usr/bin:/bin exec "$@"\n')
        for name in ("systemctl", "systemd-inhibit"):
            os.chmod(f"{tmp}/{name}", 0o755)
            runnable(f"{tmp}/{name}")
        t.wm_env = dict(t.env(), PATH=tmp + ":" + FAKE_BIN + ":/usr/bin:/bin")
        t.start_wm()
        volume_key(t, XF86_POWER)
        time.sleep(2.5)
        eq(os.path.exists(tmp + "/log"), False)
        volume_key(t, XF86_POWER)
        wait(lambda: os.path.exists(tmp + "/log"), "認めた後の電源ボタンでスリープしない")
        t.wm.send_signal(signal.SIGTERM)
        t.wm.wait(10)
    power_end(t)


@test()
def quit_menu_press_outside(t):
    """終わり方のメニューの外を押したら閉じる。押したまま「電源を切る」まで動かして離しても、電源を切らない"""
    with tempfile.TemporaryDirectory() as tmp:
        power_session(t, tmp)
        t.press_menu(22, 15, LOGO["終了"])               # 終了
        t.settle(0.3)
        x, y, w, h = menu_rect(t)
        t.move(x + w + 40 * t.s, y + h + 40 * t.s)
        xtest.fake_input(t.d, X.ButtonPress, 1)
        t.d.sync()
        t.settle()
        t.move(x + w // 2, y + h - 6 * t.s)             # 「電源を切る」の上で離す
        xtest.fake_input(t.d, X.ButtonRelease, 1)
        t.d.sync()
        t.settle(0.5)
        assert menu_rect(t) != (x, y, w, h), "メニューが閉じない"
        eq(open(tmp + "/log").read() if os.path.exists(tmp + "/log") else "", "")
        t.press_menu(22, 15, LOGO["終了"])               # 開いてすぐ (続けて押した 2 回目) に外で押しても
        xtest.fake_input(t.d, X.ButtonPress, 1)
        t.d.sync()
        t.move(x + w // 2, y + h - 6 * t.s)
        xtest.fake_input(t.d, X.ButtonRelease, 1)
        t.d.sync()
        t.settle(0.5)
        eq(menu_rect(t), (x, y, w, h))                  # 閉じず
        eq(open(tmp + "/log").read() if os.path.exists(tmp + "/log") else "", "")  # 電源も切らない
        t.key("Escape")
        t.settle(0.3)
        t.move(x + w // 2, y + 6 * t.s)                 # ポインターを「スリープ」の上に置いたまま、キーで開いて
        t.key("Alt_L", "F2")
        t.key("Up")
        ret = t.d.keysym_to_keycode(XK.string_to_keysym("Return"))
        xtest.fake_input(t.d, X.KeyPress, ret)          # 終了。t.key は待つので、XTEST で直に押す
        xtest.fake_input(t.d, X.KeyRelease, ret)
        t.d.sync()
        time.sleep(0.15)
        xtest.fake_input(t.d, X.ButtonPress, 1)         # すぐにメニューの中で押しても
        t.d.sync()
        t.move(x + w // 2, y + h - 6 * t.s)
        xtest.fake_input(t.d, X.ButtonRelease, 1)
        t.d.sync()
        t.settle(0.5)
        eq(open(tmp + "/log").read() if os.path.exists(tmp + "/log") else "", "")  # 選ばない
        t.key("Escape")
        t.wm.send_signal(signal.SIGTERM)
        t.wm.wait(10)
    power_end(t)


@test()
def power_key_other_action(t):
    """電源ボタンにほかの操作を割り当てても、スリープの直後の押下ではその操作をしない"""
    with tempfile.TemporaryDirectory() as tmp:
        power_session(t, tmp, f"bind XF86PowerOff exec touch {tmp}/pressed\n")
        t.press_menu(22, 15, LOGO["終了"])               # 終了
        t.settle(0.3)
        t.key("Return")                                 # スリープ
        wait(lambda: os.path.exists(tmp + "/log"), "メニューからスリープしない")
        volume_key(t, XF86_POWER)
        t.settle(0.5)
        eq(os.path.exists(tmp + "/pressed"), False)
        time.sleep(2.1)
        t.click(22, 15, 3)                              # 開いたままのメニューがあっても
        t.settle()
        volume_key(t, XF86_POWER)
        wait(lambda: os.path.exists(tmp + "/pressed"), "電源ボタンに割り当てたコマンドが動かない")
        t.wm.send_signal(signal.SIGTERM)
        t.wm.wait(10)
    power_end(t)


@test()
def power_key_unbound(t):
    """電源ボタンの割り当てを外すと、logind の電源ボタンの処理を止めない。ほかのキーの suspend は使える"""
    t.wm.send_signal(signal.SIGTERM)
    t.wm.wait(10)
    with tempfile.TemporaryDirectory() as tmp:
        with open(f"{tmp}/systemd-inhibit", "w") as f:
            f.write(f"#!/bin/sh\n: > {shlex.quote(tmp + "/inhibit")}\nexec cat\n")
        os.chmod(f"{tmp}/systemd-inhibit", 0o755)
        with open(f"{tmp}/systemctl", "w") as f:
            f.write(f'#!/bin/sh\necho "$*" >> {shlex.quote(tmp + "/log")}\n')
        os.chmod(f"{tmp}/systemctl", 0o755)
        runnable(f"{tmp}/systemctl")
        runnable(f"{tmp}/systemd-inhibit")
        with open(f"{tmp}/config", "w") as f:
            f.write("bind XF86PowerOff none\nbind Super+F12 suspend\n")
        t.wm_env = dict(t.env(), PATH=tmp + ":" + FAKE_BIN + ":/usr/bin:/bin")
        t.wm_args = ["-config", tmp + "/config"]
        t.start_wm()
        time.sleep(0.5)
        eq(os.path.exists(tmp + "/inhibit"), False)
        t.key("Super_L", "F12")
        wait(lambda: os.path.exists(tmp + "/log"), "ほかのキーに割り当てた suspend が動かない")
        eq(open(tmp + "/log").read(), "suspend\n")
        t.wm.send_signal(signal.SIGTERM)
        t.wm.wait(10)
    t.wm_env, t.wm_args = None, []
    t.start_wm()


@test()
def power_key_taken(t):
    """ほかのプログラムが電源ボタンをグラブしていれば、logind の電源ボタンの処理を止めない"""
    t.wm.send_signal(signal.SIGTERM)
    t.wm.wait(10)
    other = display.Display(t.name)
    other.screen().root.grab_key(other.keysym_to_keycode(XF86_POWER), 0, False, X.GrabModeAsync, X.GrabModeAsync)
    other.sync()
    with tempfile.TemporaryDirectory() as tmp:
        with open(f"{tmp}/systemd-inhibit", "w") as f:
            f.write(f"#!/bin/sh\n: > {shlex.quote(tmp + "/inhibit")}\nexec cat\n")
        os.chmod(f"{tmp}/systemd-inhibit", 0o755)
        runnable(f"{tmp}/systemd-inhibit")
        t.wm_env = dict(t.env(), PATH=tmp + ":" + FAKE_BIN + ":/usr/bin:/bin")
        t.start_wm()
        time.sleep(0.5)
        eq(os.path.exists(tmp + "/inhibit"), False)
        t.wm.send_signal(signal.SIGTERM)
        t.wm.wait(10)
    other.close()
    power_end(t)


def proc_state(pid):
    """プロセスの状態 (R、S、Z など)。なければ None"""
    try:
        with open(f"/proc/{pid}/stat") as f:
            return f.read().rsplit(")", 1)[1].split()[0]
    except (FileNotFoundError, ProcessLookupError):
        return None


def logout(t):
    """「終了」で開くメニューから「ログアウト」を選ぶ"""
    t.settle(0.3)
    t.key("Down")
    t.key("Return")


def state(t, win):
    p = win.get_full_property(t.d.intern_atom("_NET_WM_STATE"), Xatom.ATOM)
    return sorted(t.d.get_atom_name(a).replace("_NET_WM_STATE_", "") for a in p.value) if p else None


def root_prop(t, name):
    p = t.root.get_full_property(t.d.intern_atom(name), X.AnyPropertyType)
    return list(p.value) if p else None


def message(t, win, name, *data):
    ev = event.ClientMessage(window=win, client_type=t.d.intern_atom(name), data=(32, (list(data) + [0] * 5)[:5]))
    t.root.send_event(ev, event_mask=X.SubstructureRedirectMask | X.SubstructureNotifyMask)
    t.settle()


def change_state(t, win, how, *names):
    message(t, win, "_NET_WM_STATE", how, *[t.d.intern_atom("_NET_WM_STATE_" + n) for n in names])


MAX = ["MAXIMIZED_HORZ", "MAXIMIZED_VERT"]


@test()
def ewmh_root(t):
    a = t.window(200, 100, "a", pos=(100, 100))
    b = t.window(200, 100, "b", pos=(200, 150))
    eq(root_prop(t, "_NET_CLIENT_LIST"), [a.id, b.id])
    eq(root_prop(t, "_NET_CLIENT_LIST_STACKING"), [a.id, b.id])
    eq(root_prop(t, "_NET_ACTIVE_WINDOW"), [b.id])
    eq((state(t, a), state(t, b)), ([], ["FOCUSED"]))
    message(t, a, "_NET_ACTIVE_WINDOW", 1)
    eq(root_prop(t, "_NET_CLIENT_LIST"), [a.id, b.id])
    eq(root_prop(t, "_NET_CLIENT_LIST_STACKING"), [b.id, a.id])
    eq((root_prop(t, "_NET_ACTIVE_WINDOW"), t.focus()), ([a.id], a.id))
    eq((state(t, a), state(t, b)), (["FOCUSED"], []))
    check = t.d.create_resource_object("window", root_prop(t, "_NET_SUPPORTING_WM_CHECK")[0])
    eq(check.get_full_property(t.d.intern_atom("_NET_WM_NAME"), X.AnyPropertyType).value, b"s-x-window")
    a.destroy()
    b.destroy()
    t.settle()
    eq((root_prop(t, "_NET_CLIENT_LIST"), root_prop(t, "_NET_ACTIVE_WINDOW")), ([], [0]))


@test(1, 2)
def fullscreen(t):
    s = t.s
    win = t.window(200 * s, 100 * s, "f", pos=(100 * s, 100 * s), max_width=300)
    before = t.frame(win)
    dock = t.root.create_window(0, 0, 768 * s, 20 * s, 0, X.CopyFromParent)
    dock.change_property(t.d.intern_atom("_NET_WM_WINDOW_TYPE"), Xatom.ATOM, 32,
                         [t.d.intern_atom("_NET_WM_WINDOW_TYPE_DOCK")])
    dock.map()
    t.settle()
    full = (0, 0, 768 * s, 512 * s)
    change_state(t, win, 1, "FULLSCREEN")
    eq((t.frame(win), state(t, win)), (full, ["FOCUSED", "FULLSCREEN"]))
    kids = [c.id for c in t.root.query_tree().children]
    eq(kids[-1], t.frame_window(win).id)                # アイコンとパネルより前
    change_state(t, win, 2, *MAX)
    eq((t.frame(win), state(t, win)), (full, ["FOCUSED", "FULLSCREEN"] + MAX))
    change_state(t, win, 2, "FULLSCREEN")
    eq((t.frame(win), state(t, win)), (full, ["FOCUSED"] + MAX))
    change_state(t, win, 2, *MAX)                       # 縦と横の両方を反転しても、1 回だけ
    eq((t.frame(win), state(t, win)), (before, ["FOCUSED"]))
    change_state(t, win, 1, "FULLSCREEN")
    child = t.window(100 * s, 50 * s, "c", dialog=win)
    kids = [c.id for c in t.root.query_tree().children]
    eq(kids[-2:], [t.frame_window(win).id, t.frame_window(child).id])
    t.window(100 * s, 50 * s, "other")
    kids = [c.id for c in t.root.query_tree().children]
    assert kids.index(t.frame_window(win).id) < kids.index(t.frame_window(dock).id)


@test()
def state_before_map(t):
    for names, frame in ((["FULLSCREEN"], (0, 0, 768, 512)), (MAX, (0, 0, 768, 512))):
        win = t.root.create_window(0, 0, 200, 100, 0, X.CopyFromParent)
        win.change_property(t.d.intern_atom("_NET_WM_STATE"), Xatom.ATOM, 32,
                            [t.d.intern_atom("_NET_WM_STATE_" + n) for n in names])
        win.map()
        t.settle()
        eq((t.frame(win), state(t, win)), (frame, sorted(names + ["FOCUSED"])))
        change_state(t, win, 0, *names)
        eq(t.frame(win)[2:], (202, 141))
        win.unmap()
        t.settle()
        eq(state(t, win), None)


@test()
def states_over_restart(t):
    m = t.window(200, 100, "m", pos=(100, 100))
    change_state(t, m, 1, *MAX)
    f = t.window(220, 120, "f", pos=(150, 150))
    change_state(t, f, 1, *MAX)
    change_state(t, f, 1, "FULLSCREEN")
    t.window(60, 40, "menu", pos=(300, 300))            # アイコンを前に戻す
    t.press_menu(22, 15, LOGO["再起動"])
    time.sleep(0.7)
    eq(t.frame(f), (0, 0, 768, 512))
    change_state(t, f, 0, "FULLSCREEN")
    change_state(t, f, 0, *MAX)
    eq(t.frame(f), (150, 150, 222, 161))
    change_state(t, m, 0, *MAX)
    eq(t.frame(m), (100, 100, 202, 141))


@test()
def moved_maximized_over_restart(t):
    """最大化した後で動かした位置を、再起動しても保つ"""
    win = t.window(200, 100, "w", pos=(100, 100))
    change_state(t, win, 1, *MAX)
    t.drag(400, 10, 420, 60)
    at = t.frame(win)
    eq(at[:2], (20, 50))
    t.press_menu(22, 15, LOGO["再起動"])
    time.sleep(0.7)
    eq(t.frame(win), at)
    change_state(t, win, 0, *MAX)
    eq(t.frame(win), (100, 100, 202, 141))


@test()
def menu_target_forgotten(t):
    """枠のメニューを閉じた後にキーボードで開いたメニューは、前の対象に左右されない"""
    win = t.window(200, 100, "w", pos=(300, 100))
    t.key("Alt_L", "space")
    t.key("Escape")
    toplevel(t, modal=True, parent=win)                 # win を操作できなくする
    t.key("Alt_L", "F2")
    t.key("Up")                                         # 最後は「終了」
    t.key("Return")
    logout(t)
    eq(t.wm.wait(10), 0)
    t.start_wm()


@test(2)
def unreadable_resources(t):
    """読めない RESOURCE_MANAGER を、倍率の指定で上書きしない"""
    t.wm.terminate()
    t.wm.wait(10)
    other = t.d.intern_atom("UTF8_STRING")
    t.root.change_property(Xatom.RESOURCE_MANAGER, other, 8, b"XTerm*background: black\n")
    t.d.sync()
    t.start_wm()
    p = t.root.get_full_property(Xatom.RESOURCE_MANAGER, X.AnyPropertyType)
    value = p.value if isinstance(p.value, bytes) else p.value.encode()
    eq((p.property_type, value), (other, b"XTerm*background: black\n"))
    t.root.delete_property(Xatom.RESOURCE_MANAGER)


@test()
def close_request_blocked(t):
    """モーダルなウィンドウに遮られたウィンドウは、_NET_CLOSE_WINDOW でも閉じない"""
    win = t.window(200, 100, "w", delete=True, pos=(300, 100))
    m = toplevel(t, modal=True, parent=win)
    t.window(60, 40, "other", pos=(50, 300))
    while t.d.pending_events():
        t.d.next_event()
    message(t, win, "_NET_CLOSE_WINDOW")
    eq([e for e in (t.d.next_event() for _ in range(t.d.pending_events())) if e.type == X.ClientMessage], [])
    eq(t.focus(), m.id)


@test()
def primary_changed(t):
    """画面全体の大きさが変わらなくても、モニターの変更に気付く"""
    win = t.window(200, 100, "w", pos=(100, 100))
    t.move(200, 110)
    t.press()
    t.move(250, 150)
    t.run("xrandr", "--output", "screen", "--primary").wait()
    t.settle(0.5)
    t.release()
    eq(t.frame(win)[:2], (100, 100))                    # 構成が変わったので、ドラッグは取り消される


@test(2)
def resources_after_handover(t):
    """ほかのプログラムが XSETTINGS の提供を始めたら、書き足した Xft.dpi も取り除く"""
    res = lambda: t.root.get_full_property(Xatom.RESOURCE_MANAGER, Xatom.STRING)
    assert b"Xft.dpi" in bytes(res().value)
    w = t.root.create_window(0, 0, 1, 1, 0, X.CopyFromParent)
    w.set_selection_owner(t.d.intern_atom("_XSETTINGS_S0"), X.CurrentTime)
    t.settle()
    eq(res(), None)


@test()
def strut_changes_while_dragging(t):
    """自動的に隠れるパネルが場所の指定を変えても、ドラッグを続ける"""
    win = t.window(200, 100, "w", pos=(100, 100))
    dock = t.root.create_window(0, 482, 768, 30, 0, X.CopyFromParent)
    strut = t.d.intern_atom("_NET_WM_STRUT")
    dock.change_property(t.d.intern_atom("_NET_WM_WINDOW_TYPE"), Xatom.ATOM, 32,
                         [t.d.intern_atom("_NET_WM_WINDOW_TYPE_DOCK")])
    dock.map()
    t.settle()
    t.move(200, 110)
    t.press()
    t.move(220, 130)
    dock.change_property(strut, Xatom.CARDINAL, 32, [0, 0, 0, 30])
    t.settle()
    t.move(240, 150)
    t.release()
    eq(t.frame(win)[:2], (140, 140))


@test()
def long_list(t):
    """画面に収まらない一覧は、項目を送って選べる"""
    wins = [t.window(60, 40, str(i), pos=(60 + i * 5, 40 + i * 5)) for i in range(35)]
    def menu():
        g = t.root.query_tree().children[-1].get_geometry()
        assert g.height <= 512, g.height
        return g.x + g.width // 2, g.y, g.y + g.height
    t.key("Alt_L", "Shift_L", "Tab", hold=menu)         # 一番後ろ
    eq(t.focus(), wins[0].id)
    def wheel():
        x, top, bottom = menu()
        t.move(x, top + 100)
        for _ in range(10):
            xtest.fake_input(t.d, X.ButtonPress, 5)
            xtest.fake_input(t.d, X.ButtonRelease, 5)
        t.settle()
        t.click(x, bottom - 8)
    t.key("Alt_L", "Tab", hold=wheel)
    eq(t.focus(), wins[1].id)
    def hold():
        x, top, bottom = menu()
        t.move(x, bottom - 8)
        t.press()                                       # ▼ を押し続ける
        time.sleep(1.2)
        t.release()
        t.click(x, bottom - 8)                          # ▼ が消えて、最後の項目になっている
    t.key("Alt_L", "Tab", hold=hold)
    eq(t.focus(), wins[2].id)
    def keys_over_marker():
        x, top, bottom = menu()
        t.move(x, bottom - 8)                           # ▼ の上に置いたまま、キーで選ぶ
        t.key("Tab")
        t.key("Tab")
        time.sleep(0.6)
    t.key("Alt_L", "Tab", hold=keys_over_marker)
    assert t.focus() != wins[2].id


@test()
def menu_key_held(t):
    """Alt+Space を押し続けても、開いたメニューの項目を決めてしまわない"""
    win = t.window(200, 100, "w", pos=(100, 100))
    at = t.frame(win)
    codes = [t.d.keysym_to_keycode(XK.string_to_keysym(n)) for n in ("Alt_L", "space")]
    for k in codes:
        xtest.fake_input(t.d, X.KeyPress, k)
        t.settle()
    time.sleep(1.5)
    for k in reversed(codes):
        xtest.fake_input(t.d, X.KeyRelease, k)
    t.settle()
    eq(t.frame(win), at)
    t.key("space")                                      # 押し直せば決まる
    eq(t.frame(win), (0, 0, 768, 512))


@test()
def foreign_states(t):
    """扱わない _NET_WM_STATE は、いくつあっても残す"""
    win = t.window(200, 100, "w", pos=(100, 100))
    a = t.d.intern_atom("_NET_WM_STATE")
    many = [t.d.intern_atom(f"_TEST_STATE_{i}") for i in range(100)]
    win.change_property(a, Xatom.ATOM, 32, many)
    t.settle()
    change_state(t, win, 1, *MAX)
    eq(list(win.get_full_property(a, Xatom.ATOM).value)[-100:], many)


@test(2)
def xdefaults_kept(t):
    """RESOURCE_MANAGER を作ると ~/.Xdefaults が読まれなくなるので、ファイルがあれば作らない"""
    res = lambda: t.root.get_full_property(Xatom.RESOURCE_MANAGER, Xatom.STRING)
    with tempfile.TemporaryDirectory() as home:
        t.wm_env = dict(t.env(), HOME=home)
        for text in (None, "XTerm*background: black\n", "Xft.dpi: 120\n"):
            t.wm.terminate()
            t.wm.wait(10)
            eq(res(), None)
            if text:
                with open(os.path.join(home, ".Xdefaults"), "w") as f:
                    f.write(text)
            t.start_wm()
            eq(res() is None, text is not None)


@test()
def quiet_modal_for_holder(t):
    """画面上のキーボードがアクティブなとき、入力先の親を遮るモーダルが静かに開いたら、入力を止める"""
    a = t.window(200, 100, "a", pos=(100, 100))
    toplevel(t, take=False)
    eq(t.focus(), a.id)
    m = t.root.create_window(100, 300, 120, 80, 0, X.CopyFromParent)
    m.change_property(t.d.intern_atom("_NET_WM_USER_TIME"), Xatom.CARDINAL, 32, [0])
    m.change_property(t.d.intern_atom("_NET_WM_STATE"), Xatom.ATOM, 32, [t.d.intern_atom("_NET_WM_STATE_MODAL")])
    m.set_wm_transient_for(a)
    m.map()
    t.settle()
    assert t.focus() not in (a.id, m.id), t.focus()


@test()
def fullscreen_from_moved_max(t):
    """最大化してから動かした位置に、全画面表示をやめると戻る。再起動しても変わらない"""
    win = t.window(200, 100, "w", pos=(100, 100))
    change_state(t, win, 1, *MAX)
    t.drag(400, 10, 420, 60)
    at = t.frame(win)
    for again in (False, True):
        change_state(t, win, 1, "FULLSCREEN")
        eq(t.frame(win), (0, 0, 768, 512))
        if again:
            t.key("Alt_L", "F2")
            t.key("Up")                                 # 下から数えて 2 つ目
            t.key("Up")
            t.key("Return")                             # 再起動
            time.sleep(0.7)
            eq(t.frame(win), (0, 0, 768, 512))
        change_state(t, win, 0, "FULLSCREEN")
        eq(t.frame(win), at)
    change_state(t, win, 0, *MAX)
    eq(t.frame(win), (100, 100, 202, 141))


@test()
def keys_at_limit(t):
    """画面の端や大きさの限度で止まった後、逆の向きのキーですぐに戻る"""
    win = t.window(200, 100, "w", pos=(100, 20))
    t.key("Alt_L", "F7")
    for _ in range(10):
        t.key("Up")
    t.key("Down")
    t.key("Return")
    eq(t.frame(win)[:2], (100, 8))
    win.set_wm_normal_hints(flags=Xutil.PMaxSize, max_width=216, max_height=116)
    t.settle()
    t.key("Alt_L", "F8")
    for _ in range(10):
        t.key("Right")
    t.key("Left")
    t.key("Return")
    eq(t.frame(win)[2], 202 + 8)


@test()
def menu_on_tiny_monitor(t):
    """メニューの 3 行分より低いモニターでも、枠のメニューを開ける"""
    win = t.window(200, 10, "w", pos=(100, 0))
    t.run("xrandr", "--setmonitor", "M", "768/200x32/10+0+0", "none").wait()
    t.settle(0.5)
    t.key("Alt_L", "space")
    t.key("Escape")
    eq(t.wm.poll(), None)
    eq(t.focus(), win.id)


@test()
def keys_resize_aspect(t):
    """縦横比が決まっているウィンドウも、矢印キーで大きくも小さくもできる"""
    for w, h in ((200, 200), (160, 90)):
        win = t.window(w, h, "w", pos=(100, 50))
        win.set_wm_normal_hints(flags=Xutil.PAspect, min_aspect={"num": w, "denum": h}, max_aspect={"num": w, "denum": h})
        t.settle()
        for key, sign in (("Right", 1), ("Down", 1), ("Left", -1), ("Up", -1)):
            before = win.get_geometry()
            t.key("Alt_L", "F8")
            for _ in range(5):
                t.key(key)
            t.key("Return")
            g = win.get_geometry()
            assert (g.width - before.width) * sign >= 20, (key, before.width, g.width)
            assert abs(g.width * h - g.height * w) <= 2 * max(w, h), (g.width, g.height)
        win.destroy()


@test()
def switch_survives_notification(t):
    """Alt+Tab の途中で通知が消えても、選んでいる途中の一覧は残る"""
    a, b = (t.window(150, 80, n, pos=(60 + i * 200, 100)) for i, n in enumerate("ab"))
    note = t.root.create_window(600, 10, 100, 40, 0, X.CopyFromParent)
    note.change_property(t.d.intern_atom("_NET_WM_WINDOW_TYPE"), Xatom.ATOM, 32,
                         [t.d.intern_atom("_NET_WM_WINDOW_TYPE_NOTIFICATION")])
    note.map()
    t.settle()
    t.key("Alt_L", "Tab", hold=lambda: (note.destroy(), t.settle()))
    eq(t.focus(), a.id)


@test()
def exec_key_held(t):
    """コマンドを割り当てたキーを押し続けても、1 回だけ実行する。キーの名前は大文字でも小文字でもよい"""
    with tempfile.TemporaryDirectory() as home:
        os.makedirs(home + "/s-x-window")
        with open(home + "/s-x-window/config", "w") as f:
            f.write(f"bind Super+Space exec echo >> {home}/ran\n")
        t.wm.terminate()
        t.wm.wait(10)
        t.wm_env = dict(t.env(), XDG_CONFIG_HOME=home)
        t.start_wm()
        codes = [t.d.keysym_to_keycode(XK.string_to_keysym(n)) for n in ("Super_L", "space")]
        for k in codes:
            xtest.fake_input(t.d, X.KeyPress, k)
            t.settle()
        time.sleep(1.5)
        for k in reversed(codes):
            xtest.fake_input(t.d, X.KeyRelease, k)
        t.settle()
        wait(lambda: os.path.exists(home + "/ran"), "コマンドが動かない")
        time.sleep(0.3)
        eq(open(home + "/ran").read(), "\n")


@test()
def monitor_change_closes_menu(t):
    """モニターの構成が変わったら、開いているメニューを閉じて、ウィンドウに入力できる状態に戻す"""
    win = t.window(200, 100, "w", pos=(100, 100))
    n = len(t.root.query_tree().children)
    t.key("Alt_L", "space")
    eq(len(t.root.query_tree().children), n + 1)
    t.run("xrandr", "--setmonitor", "M", "400/200x512/200+0+0", "none").wait()
    t.settle(0.5)
    eq(len(t.root.query_tree().children), n)
    eq(t.root.grab_keyboard(False, X.GrabModeAsync, X.GrabModeAsync, X.CurrentTime), X.GrabSuccess)
    t.d.ungrab_keyboard(X.CurrentTime)
    eq(t.wm.poll(), None)


@test()
def frame_off_while_maximized(t):
    """最大化中に枠がなくなっても、最大の大きさを超えない"""
    win = t.window(200, 100, "w", pos=(100, 100))
    win.set_wm_normal_hints(flags=Xutil.PMaxSize, max_width=400, max_height=300)
    t.settle()
    change_state(t, win, 1, *MAX)
    g = win.get_geometry()
    eq((g.width, g.height), (400, 300))
    win.change_property(t.d.intern_atom("_MOTIF_WM_HINTS"), t.d.intern_atom("_MOTIF_WM_HINTS"), 32, [2, 0, 0, 0, 0])
    t.settle()
    g = win.get_geometry()
    eq((g.width, g.height), (400, 300))


@test()
def move_across_stacked(t):
    """上下に並んだモニターの境目を、キーボードの移動で越えられる。画面の端では止まる"""
    for name, y, out in (("T", 0, "screen"), ("B", 256, "none")):
        subprocess.run(["xrandr", "--setmonitor", name, f"768/200x256/65+0+{y}", out], env=t.env(), check=True,
                       stdout=subprocess.DEVNULL)
    t.settle(0.5)
    win = t.window(200, 60, "w", pos=(300, 256))
    eq(t.frame(win)[1], 256)
    for keys, want in ((["Up"], 240), (["Down"], 256), (["Shift_L", "Up"], 240), (["Shift_L", "Down"], 256)):
        t.key("Alt_L", "F7")
        t.key(*keys)
        t.key("Return")
        eq((keys, t.frame(win)[:2]), (keys, (300, want)))
    win.configure(y=0)
    t.settle()
    t.key("Alt_L", "F7")
    for _ in range(3):
        t.key("Up")
    t.key("Down")
    t.key("Return")
    eq(t.frame(win)[:2], (300, 8))
    for name, y, h in (("T", 0, 200), ("B", 260, 252)):     # 間が空いていても越える
        subprocess.run(["xrandr", "--delmonitor", name], env=t.env(), check=True, stdout=subprocess.DEVNULL)
        subprocess.run(["xrandr", "--setmonitor", name, f"768/200x{h}/65+0+{y}", "screen" if name == "T" else "none"],
                       env=t.env(), check=True, stdout=subprocess.DEVNULL)
    t.settle(0.5)
    win.configure(y=184)
    t.settle()
    eq(t.frame(win)[1], 184)
    for key, want in (("Down", 260), ("Up", 184)):
        t.key("Alt_L", "F7")
        t.key(key)
        t.key("Return")
        eq((key, t.frame(win)[:2]), (key, (300, want)))


@test()
def filled_after_mirror(t):
    """ミラー表示を経ても、広げたウィンドウは元のモニターに戻る"""
    def monitors(*places):
        os.kill(t.wm.pid, signal.SIGSTOP)
        for m in ("L", "R"):
            subprocess.run(["xrandr", "--delmonitor", m], env=t.env(), stderr=subprocess.DEVNULL)
        for name, x, out in zip("LR", places, ("screen", "none")):
            subprocess.run(["xrandr", "--setmonitor", name, f"384/100x512/130+{x}+0", out], env=t.env(), check=True,
                           stdout=subprocess.DEVNULL)
        os.kill(t.wm.pid, signal.SIGCONT)
        t.settle(0.5)
    monitors(0, 384)
    win = t.window(200, 100, "w", pos=(450, 200))
    change_state(t, win, 1, *MAX)
    eq(t.frame(win)[0], 384)
    monitors(0, 0)
    eq(t.frame(win)[0], 0)
    monitors(0, 384)
    eq(t.frame(win)[0], 384)


@test()
def filled_stays_on_monitor(t):
    """広げたウィンドウは、再起動や、モニターの幅の変更の後も、同じモニターに広げる。画面より大きくても移らない"""
    def monitors(left):
        os.kill(t.wm.pid, signal.SIGSTOP)               # 途中の、モニターが 1 つだけの状態を見せない
        for m in ("L", "R"):
            subprocess.run(["xrandr", "--delmonitor", m], env=t.env(), stderr=subprocess.DEVNULL)
        for name, x, w, out in (("L", 0, left, "screen"), ("R", left, 768 - left, "none")):
            subprocess.run(["xrandr", "--setmonitor", name, f"{w}/100x512/130+{x}+0", out], env=t.env(), check=True,
                           stdout=subprocess.DEVNULL)
        os.kill(t.wm.pid, signal.SIGCONT)
        t.settle(0.5)
    for names in (("FULLSCREEN",), MAX, (*MAX, "FULLSCREEN")):
        monitors(384)
        win = t.window(200, 100, "w", pos=(450, 200))
        change_state(t, win, 1, *names)
        eq((names, t.frame(win)), (names, (384, 0, 384, 512)))
        t.press_menu(22, 15, LOGO["再起動"])
        time.sleep(0.7)
        eq((names, t.frame(win)), (names, (384, 0, 384, 512)))
        monitors(500)
        eq((names, t.frame(win)), (names, (500, 0, 268, 512)))
        win.destroy()
        t.settle()
    monitors(384)
    win = t.window(200, 100, "w", pos=(100, 200))
    change_state(t, win, 1, *MAX)
    win.set_wm_normal_hints(flags=Xutil.PMinSize, min_width=900, min_height=50)
    t.settle()
    monitors(380)
    eq(t.frame(win)[0], 0)
    win.destroy()
    monitors(600)
    win = t.window(100, 100, "w", pos=(100, 200))
    win.set_wm_normal_hints(flags=Xutil.PMaxSize, max_width=150, max_height=150)
    t.settle()
    change_state(t, win, 1, *MAX)
    x = t.frame(win)[0]
    monitors(250)                                       # 前の左のモニターの中央は、いまは右のモニターにある
    eq(t.frame(win)[0], x)
    change_state(t, win, 0, *MAX)
    change_state(t, win, 1, *MAX)
    eq(t.frame(win)[0], x)


@test()
def fullscreen_over_monitor_change(t):
    """全画面表示の間にモニターの並びが入れ替わっても、解除すると同じモニターに最大化する"""
    def monitors(*names):
        for m in ("L", "R"):
            subprocess.run(["xrandr", "--delmonitor", m], env=t.env(), stderr=subprocess.DEVNULL)
        for name, x, w, out in names:
            subprocess.run(["xrandr", "--setmonitor", name, f"{w}/100x512/130+{x}+0", out], env=t.env(), check=True,
                           stdout=subprocess.DEVNULL)
        t.settle(0.5)
    monitors(("L", 0, 384, "screen"), ("R", 384, 384, "none"))
    win = t.window(200, 100, "w", pos=(150, 100))
    change_state(t, win, 1, *MAX)
    eq(t.frame(win), (0, 0, 384, 512))
    change_state(t, win, 1, "FULLSCREEN")
    monitors(("L", 0, 100, "screen"), ("R", 100, 668, "none"))
    full = t.frame(win)
    win.change_attributes(event_mask=X.StructureNotifyMask)
    t.settle()
    while t.d.pending_events():
        t.d.next_event()
    change_state(t, win, 0, "FULLSCREEN")
    eq(t.frame(win), full)
    sizes = {(e.width, e.height) for e in (t.d.next_event() for _ in range(t.d.pending_events())) if e.type == X.ConfigureNotify}
    eq(len(sizes), 1)                                   # 途中の大きさをはさまない


@test()
def long_press_then_key_move(t):
    """背景を押したままキーで移動を始めたら、長押しのメニューを開かず、キーで決められる"""
    win = t.window(200, 100, "w", pos=(100, 100))
    t.move(600, 400)
    t.press(1)
    t.key("Alt_L", "F7")
    time.sleep(0.9)
    t.key("Right")
    t.key("Return")
    t.release(1)
    eq(t.frame(win)[:2], (108, 100))
    t.key("Alt_L", "F10")
    eq(t.frame(win), (0, 0, 768, 512))


@test()
def keys_resize_hints(t):
    """縦横比、刻み、最大のどの組み合わせでも、矢印キーで大きくした後、小さくできる"""
    codes = {n: t.d.keysym_to_keycode(XK.string_to_keysym(n)) for n in ("Right", "Left", "Down", "Up")}
    def push(win, name, n):
        for _ in range(n):
            xtest.fake_input(t.d, X.KeyPress, codes[name])
            xtest.fake_input(t.d, X.KeyRelease, codes[name])
        t.settle()
        o = [c for c in t.root.query_tree().children if c.get_attributes().map_state == X.IsViewable][-1].get_geometry()
        return o.width, o.height
    bad = []
    for aspect in (None, (1, 1), (16, 9)):
        for inc in (None, (10, 12)):
            for cap in (None, 30):
                for grow, shrink, i in (("Right", "Left", 0), ("Down", "Up", 1)):
                    w, h = (640, 360) if aspect == (16, 9) else (240, 240)
                    hints = dict(flags=0)
                    if aspect:
                        r = {"num": aspect[0], "denum": aspect[1]}
                        hints.update(min_aspect=r, max_aspect=r)
                        hints["flags"] |= Xutil.PAspect
                    if inc:
                        hints.update(width_inc=inc[0], height_inc=inc[1])
                        hints["flags"] |= Xutil.PResizeInc
                    if cap:
                        hints.update(max_width=w + cap, max_height=h + cap)
                        hints["flags"] |= Xutil.PMaxSize
                    win = t.window(w, h, "w", pos=(20, 20))
                    win.set_wm_normal_hints(**hints)
                    t.settle()
                    t.key("Alt_L", "F8")
                    a = push(win, grow, 0)
                    b = push(win, grow, 45)
                    c = push(win, shrink, 45)
                    t.key("Escape")
                    grew = b[i] > a[i] or bool(cap and aspect and inc)  # 300×300 のように、次の大きさが最大を超えることがある
                    if not grew or c[i] >= b[i]:
                        bad.append((aspect, inc, cap, grow, a, b, c))
                    win.destroy()
                    t.settle()
    eq(bad, [])


@test()
def struts(t):
    win = t.window(200, 100, "w", pos=(100, 100))
    dock = t.root.create_window(0, 482, 768, 30, 0, X.CopyFromParent)
    dock.change_property(t.d.intern_atom("_NET_WM_WINDOW_TYPE"), Xatom.ATOM, 32,
                         [t.d.intern_atom("_NET_WM_WINDOW_TYPE_DOCK")])
    dock.change_property(t.d.intern_atom("_NET_WM_STRUT_PARTIAL"), Xatom.CARDINAL, 32, [0, 0, 0, 30] + [0] * 6 + [0, 767])
    dock.map()
    t.settle()
    eq(root_prop(t, "_NET_WORKAREA"), [0, 0, 768, 482] * 4)
    change_state(t, win, 1, *MAX)
    eq(t.frame(win), (0, 0, 768, 482))
    dock.destroy()
    t.settle()
    eq((root_prop(t, "_NET_WORKAREA"), t.frame(win)), ([0, 0, 768, 512] * 4, (0, 0, 768, 512)))


@test()
def excessive_strut(t):
    """取りすぎているパネルだけを無視し、ほかのパネルは避ける"""
    def dock(x, y, w, h, strut):
        d = t.root.create_window(x, y, w, h, 0, X.CopyFromParent)
        d.change_property(t.d.intern_atom("_NET_WM_WINDOW_TYPE"), Xatom.ATOM, 32,
                          [t.d.intern_atom("_NET_WM_WINDOW_TYPE_DOCK")])
        d.change_property(t.d.intern_atom("_NET_WM_STRUT"), Xatom.CARDINAL, 32, strut)
        d.map()
        t.settle()
    dock(0, 0, 768, 40, [0, 0, 40, 0])
    dock(0, 40, 20, 100, [700, 0, 0, 0])
    eq(root_prop(t, "_NET_WORKAREA"), [0, 40, 768, 472] * 4)


@test()
def switch_by_click(t):
    """Alt+Tab の一覧は、クリックでも選べる。外側をクリックして閉じても、後のメニューに影響しない"""
    a, b, c = (t.window(150, 80, n, delete=True, pos=(60 + i * 200, 300)) for i, n in enumerate("abc"))
    def list_at():
        top = t.root.query_tree().children[-1].get_geometry()
        return top.x, top.y, top.width, top.height
    def pick():
        x, y, w, h = list_at()
        t.click(x + w // 2, y + h - 8)                  # 一番後ろの a
    t.key("Alt_L", "Tab", hold=pick)
    eq(t.focus(), a.id)
    t.key("Alt_L", "Tab", hold=lambda: t.click(700, 500))
    eq(t.focus(), a.id)
    t.key("Alt_L", "space")
    t.key("Up")                                         # 枠のメニューの最後は「閉じる」
    t.key("Return")
    got = [e for e in (t.d.next_event() for _ in range(t.d.pending_events())) if e.type == X.ClientMessage]
    eq([(e.window.id, e.data[1][0]) for e in got], [(a.id, t.d.intern_atom("WM_DELETE_WINDOW"))])


@test()
def click_while_moving_by_keys(t):
    """キーボードで動かしている間のクリックは、ポインターの位置に関係なく、そこで確定する"""
    win = t.window(200, 100, "w", pos=(100, 100))
    t.move(500, 400)
    t.key("Alt_L", "F7")
    t.click(600, 450)
    eq(t.frame(win)[:2], (100, 100))
    t.key("Alt_L", "F7")
    t.key("Right")
    t.press()
    t.move(300, 300)
    t.release()
    eq(t.frame(win)[:2], (108, 100))
    t.drag(200, 110, 210, 120)                          # グラブが残っていない
    eq(t.frame(win)[:2], (118, 110))


@test()
def moveresize_other_button(t):
    """中ボタンで始めたドラッグは、中ボタンを離すと終わる"""
    win = t.window(200, 100, "csd", pos=(200, 200), motif=0)
    t.move(250, 210)
    for given in (2, 0):
        x, y, w, h = t.frame(win)
        t.move(x + 50, y + 10)
        xtest.fake_input(t.d, X.ButtonPress, 2)
        t.settle()
        t.d.ungrab_pointer(X.CurrentTime)
        message(t, win, "_NET_WM_MOVERESIZE", x + 50, y + 10, 8, given, 1)
        t.move(x + 80, y + 50)
        xtest.fake_input(t.d, X.ButtonRelease, 2)
        t.settle()
        eq(t.frame(win)[:2], (x + 30, y + 40))
        t.move(400, 100)
        eq(t.frame(win)[:2], (x + 30, y + 40))


@test()
def close_key_held(t):
    """Alt+F4 を押し続けても、「もう一度求められたら終了させる」の 2 回目とみなさない"""
    a = t.window(100, 60, "a", pos=(100, 100))
    t.window(100, 60, "b", pos=(300, 100))
    codes = [t.d.keysym_to_keycode(XK.string_to_keysym(n)) for n in ("Alt_L", "F4")]
    for k in codes:
        xtest.fake_input(t.d, X.KeyPress, k)
        t.settle()
    time.sleep(1.5)
    for k in reversed(codes):
        xtest.fake_input(t.d, X.KeyRelease, k)
    t.settle()
    a.get_geometry()                                    # 接続が切られていれば例外になる


@test()
def quiet_open(t):
    """_NET_WM_USER_TIME が 0 のウィンドウは、アクティブにしないで開く"""
    def quiet(x, parent=None, modal=False):
        w = t.root.create_window(x, 100, 120, 80, 0, X.CopyFromParent)
        w.change_property(t.d.intern_atom("_NET_WM_USER_TIME"), Xatom.CARDINAL, 32, [0])
        w.set_wm_normal_hints(flags=Xutil.USPosition)
        if parent:
            w.set_wm_transient_for(parent)
        if modal:
            w.change_property(t.d.intern_atom("_NET_WM_STATE"), Xatom.ATOM, 32, [t.d.intern_atom("_NET_WM_STATE_MODAL")])
        w.map()
        t.settle()
        return w
    back = t.window(200, 100, "back", pos=(50, 50))
    a = t.window(200, 100, "a", pos=(60, 60))
    q = quiet(300)
    eq((t.stack(back, a, q), t.focus()), ([back, q, a], a.id))
    c = quiet(400, back)
    eq((t.stack(back, a, q, c), t.focus()), ([back, c, q, a], a.id))
    m = quiet(500, a, True)
    eq((t.stack(a, m), root_prop(t, "_NET_ACTIVE_WINDOW")), ([a, m], [a.id]))
    def still():
        assert t.focus() not in (a.id, m.id)
        eq(root_prop(t, "_NET_ACTIVE_WINDOW"), [a.id])
    still()
    q.destroy()                                         # 関係のないウィンドウが変わっても、m はアクティブにならない
    t.settle()
    still()
    c.set_wm_protocols([t.d.intern_atom("WM_TAKE_FOCUS")])
    t.settle()
    still()
    change_state(t, c, 1, "MODAL")
    still()
    c.change_property(t.d.intern_atom("_NET_WM_WINDOW_TYPE"), Xatom.ATOM, 32,
                      [t.d.intern_atom("_NET_WM_WINDOW_TYPE_DIALOG")])
    t.settle()
    still()
    m.destroy()
    t.settle()
    eq(t.focus(), a.id)
    m, n = quiet(500, a, True), quiet(520, a, True)
    still()
    change_state(t, n, 0, "MODAL")                      # 片方がモーダルでなくなれば、残ったほうをアクティブにする
    eq((t.focus(), root_prop(t, "_NET_ACTIVE_WINDOW")), (m.id, [m.id]))
    m.destroy()
    t.settle()


@test()
def moveresize(t):
    win = t.window(200, 100, "csd", pos=(200, 200), motif=0)
    x, y, w, h = t.frame(win)
    t.move(x + 50, y + 10)
    xtest.fake_input(t.d, X.ButtonPress, 1)
    t.settle()
    t.d.ungrab_pointer(X.CurrentTime)
    message(t, win, "_NET_WM_MOVERESIZE", x + 50, y + 10, 8, 1, 1)
    t.move(x + 80, y + 50)
    t.release()
    eq(t.frame(win), (x + 30, y + 40, w, h))
    x, y = x + 30, y + 40
    t.move(x, y)
    xtest.fake_input(t.d, X.ButtonPress, 1)
    t.settle()
    t.d.ungrab_pointer(X.CurrentTime)
    message(t, win, "_NET_WM_MOVERESIZE", x, y, 0, 1, 1)                # 左上の角
    t.move(x - 20, y - 10)
    t.release()
    eq(t.frame(win), (x - 20, y - 10, w + 20, h + 10))
    message(t, win, "_NET_WM_MOVERESIZE", x, y, 8, 1, 1)                # ボタンはもう離れている
    t.move(x + 100, y + 100)
    eq(t.frame(win), (x - 20, y - 10, w + 20, h + 10))


@test()
def modal_by_message(t):
    a = t.window(200, 100, "a", pos=(50, 50))
    c = t.window(100, 60, "c", pos=(300, 300), dialog=a)
    t.click(100, 120)
    eq(t.focus(), a.id)
    change_state(t, c, 1, "MODAL")
    eq((t.focus(), state(t, c)), (c.id, ["FOCUSED", "MODAL"]))
    d = t.window(100, 60, "d", delete=True)
    while t.d.pending_events():
        t.d.next_event()
    message(t, d, "_NET_CLOSE_WINDOW", 12345)
    eq([e.data[1][1] for e in (t.d.next_event() for _ in range(t.d.pending_events())) if e.type == X.ClientMessage], [12345])


@test()
def request_extents(t):
    win = t.root.create_window(0, 0, 100, 100, 0, X.CopyFromParent)
    message(t, win, "_NET_REQUEST_FRAME_EXTENTS")
    eq(list(win.get_full_property(t.d.intern_atom("_NET_FRAME_EXTENTS"), Xatom.CARDINAL).value), [1, 1, 22, 19])


@test()
def resolution_change(t):
    m = t.window(200, 100, "m", pos=(100, 100))
    change_state(t, m, 1, *MAX)
    far = t.window(100, 50, "far", pos=(650, 420))
    for args in (["--newmode", "small", "25", "640", "656", "752", "800", "400", "401", "404", "420"],
                 ["--addmode", "screen", "small"], ["--output", "screen", "--mode", "small"]):
        subprocess.run(["xrandr", *args], env=t.env(), check=True)
    t.settle(0.5)
    g = t.root.get_geometry()
    eq((g.width, g.height), (640, 400))
    eq(t.frame(m), (0, 0, 640, 400))
    eq(t.frame(far)[:2], (624, 384))
    eq(root_prop(t, "_NET_DESKTOP_GEOMETRY"), [640, 400])


def filled(t, w):
    """_NET_WM_STATE のうち、広げ方を表すもの"""
    p = w.get_full_property(t.d.intern_atom("_NET_WM_STATE"), Xatom.ATOM)
    names = {t.d.get_atom_name(a) for a in (p.value if p else [])}
    return "".join(k for k in "VH" if f"_NET_WM_STATE_MAXIMIZED_{'VERT' if k == 'V' else 'HORZ'}" in names)


def iconic(t, w):
    """隠してあるか。画面、WM_STATE、_NET_WM_STATE がそろっているかも確かめる"""
    p = w.get_full_property(t.d.intern_atom("WM_STATE"), X.AnyPropertyType)
    q = w.get_full_property(t.d.intern_atom("_NET_WM_STATE"), Xatom.ATOM)
    got = (p.value[0] == 3, w.get_attributes().map_state != X.IsViewable,
           t.d.intern_atom("_NET_WM_STATE_HIDDEN") in (q.value if q else []))
    assert len(set(got)) == 1, got
    return got[0]


def tray_at(i):
    return 20, 124 + 31 * i + 10


def tray_count(t):
    """左端のアイコンの下に並んでいる、隠したウィンドウのアイコンの数"""
    for c in t.root.query_tree().children:
        g = c.get_geometry()
        if (g.x, g.y, g.width) == (0, 124 * t.s, 45 * t.s) and c.get_attributes().map_state == X.IsViewable:
            return g.height // (31 * t.s)
    return 0


@test(1, 2)
def hide_and_show(t):
    """隠すと左端にアイコンが出て、クリックすると元の位置に戻る"""
    s = t.s
    a = t.window(200, 100, "a", pos=(100 * s, 150 * s))
    b = t.window(200, 100, "b", pos=(300 * s, 250 * s))
    at = t.frame(b)
    t.key("Super_L", "h")
    eq((iconic(t, a), iconic(t, b), t.focus(), tray_count(t)), (False, True, a.id, 1))
    t.key("Super_L", "h")                               # 1 つも残らない
    eq((iconic(t, a), tray_count(t)), (True, 2))
    assert t.focus() not in (a.id, b.id)
    t.key("Super_L", "h")
    x, y = tray_at(0)
    t.click(x * s, y * s)                               # 先に隠した b
    eq((iconic(t, a), iconic(t, b), t.focus(), t.frame(b), tray_count(t)), (True, False, b.id, at, 1))
    t.key("Super_L", "Shift_L", "h")
    eq((iconic(t, a), t.focus(), tray_count(t)), (False, a.id, 0))
    t.key("Super_L", "Shift_L", "h")


@test()
def hide_menu(t):
    """枠のメニューから隠し、アイコンのメニューから出す、閉じる"""
    a = t.window(200, 100, "a", pos=(100, 200), delete=True)
    t.key("Alt_L", "space")
    t.key("Up")
    t.key("Up")
    t.key("Return")
    assert iconic(t, a)
    for row in (0, 1):
        t.click(*tray_at(0), 3)
        mx, my, _, _ = menu_rect(t)
        t.click(mx + 20, my + 16 * row + 10)
        if row == 0:
            assert not iconic(t, a)
            t.key("Super_L", "h")
    assert any(e.type == X.ClientMessage for e in (t.d.next_event() for _ in range(t.d.pending_events())))


@test()
def hide_family(t):
    """親子は一緒に隠し、一緒に出す。隠している間に開いた子は、親と一緒に出る"""
    other = t.window(100, 60, "other", pos=(500, 300))
    a = t.window(200, 100, "a", pos=(100, 200))
    child = t.window(80, 40, "child", dialog=a, pos=(150, 220))
    t.key("Super_L", "h")
    eq((iconic(t, a), iconic(t, child), tray_count(t), t.focus()), (True, True, 1, other.id))
    t.click(*tray_at(0))
    eq((iconic(t, a), iconic(t, child), tray_count(t)), (False, False, 0))
    eq(t.stack(a, child), [a, child])
    t.key("Super_L", "h")
    late = t.window(80, 40, "late", dialog=a, pos=(160, 230))
    eq((iconic(t, a), iconic(t, late), t.focus()), (False, False, late.id))
    late.unmap()                                        # 親が出ていれば、隠した状態では開かない
    t.settle()
    late.set_wm_hints(flags=Xutil.StateHint, initial_state=3)
    late.map()
    t.settle()
    eq((iconic(t, a), iconic(t, late), tray_count(t)), (False, False, 0))


@test()
def hide_family_front(t):
    """最後に隠したものを出すとき、親も一緒に前に出る"""
    other = t.window(100, 60, "other", pos=(500, 300))
    a = t.window(200, 100, "a", pos=(100, 200))
    child = t.window(80, 40, "child", dialog=a, pos=(150, 220))
    t.click(120, 210)                                   # 親をアクティブにしてから隠す
    eq(t.focus(), a.id)
    t.key("Super_L", "h")
    late = t.window(100, 60, "late", pos=(400, 100))
    t.key("Super_L", "Shift_L", "h")
    eq(t.stack(other, late, a, child), [other, late, a, child])


@test()
def hide_late_windows(t):
    """隠したウィンドウに関係するものが後から開いても、片方だけが画面に出ることはない"""
    leader = t.root.create_window(0, 0, 1, 1, 0, X.CopyFromParent)
    def make(title, **kw):
        w = t.root.create_window(200, 200, 100, 60, 0, X.CopyFromParent)
        w.set_wm_name(title)
        w.set_wm_hints(flags=Xutil.WindowGroupHint | Xutil.StateHint, window_group=leader, initial_state=kw.get("state", 1))
        if "parent" in kw:
            w.set_wm_transient_for(kw["parent"])
        if kw.get("quiet"):
            w.change_property(t.d.intern_atom("_NET_WM_USER_TIME"), Xatom.CARDINAL, 32, [0])
        if kw.get("modal"):
            w.change_property(t.d.intern_atom("_NET_WM_STATE"), Xatom.ATOM, 32, [t.d.intern_atom("_NET_WM_STATE_MODAL")])
        w.map()
        t.settle()
        return w
    a = make("a")
    other = t.window(100, 60, "other", pos=(500, 300))
    x, y, _, _ = t.frame(a)
    t.click(x + 30, y + 10)
    eq(t.focus(), a.id)
    t.key("Super_L", "h")
    q = make("quiet", parent=a, quiet=True)             # アクティブにならない子は、親と一緒に隠れる
    eq((iconic(t, a), iconic(t, q), tray_count(t), t.focus()), (True, True, 1, other.id))
    t.click(*tray_at(0))
    eq((iconic(t, a), iconic(t, q)), (False, False))
    q.destroy()
    m = make("modal", modal=True, state=3)              # 遮られるウィンドウが出ていれば、モーダルも出る
    eq((iconic(t, a), iconic(t, m), t.focus()), (False, False, m.id))


@test()
def hide_changed(t):
    """隠している間に種類や親が変わっても、出せなくならない"""
    kind = t.d.intern_atom("_NET_WM_WINDOW_TYPE")
    a = t.window(200, 100, "a", pos=(100, 200))
    b = t.window(200, 100, "b", pos=(400, 200))
    t.key("Super_L", "h")
    b.change_property(kind, Xatom.ATOM, 32, [t.d.intern_atom("_NET_WM_WINDOW_TYPE_SPLASH")])
    t.settle()
    eq((iconic(t, b), tray_count(t)), (False, 0))
    b.change_property(kind, Xatom.ATOM, 32, [t.d.intern_atom("_NET_WM_WINDOW_TYPE_NORMAL")])
    t.settle()
    t.click(500, 210)
    t.key("Super_L", "h")
    assert iconic(t, b)
    b.set_wm_transient_for(a)
    t.settle()
    eq((iconic(t, a), iconic(t, b), tray_count(t)), (False, False, 0))


@test()
def hide_near_icons(t):
    """左端のアイコンのすぐ下にあったウィンドウも、同じ位置に戻る。遮られている親は、メニューから閉じられない"""
    a = t.window(100, 60, "a", pos=(-60, 126), delete=True)
    at = t.frame(a)
    t.key("Super_L", "h")
    t.click(*tray_at(0))
    eq(t.frame(a), at)
    m = t.window(80, 40, "m", dialog=a, pos=(300, 300))
    change_state(t, m, 1, "MODAL")
    t.key("Super_L", "h")
    t.click(*tray_at(0), 3)
    mx, my, _, _ = menu_rect(t)
    t.click(mx + 20, my + 16 + 10)
    eq((iconic(t, a), iconic(t, m)), (True, True))


@test()
def hide_requests(t):
    """アプリからの要求: 最小化、隠した状態で開く、開き直す、前に出す、閉じる"""
    b = t.window(100, 60, "b", pos=(500, 300))
    a = t.window(200, 100, "a", pos=(100, 200))
    message(t, a, "WM_CHANGE_STATE", 3)
    eq((iconic(t, a), t.focus()), (True, b.id))
    a.configure(stack_mode=X.Above)
    t.settle()
    eq((iconic(t, a), t.focus()), (True, b.id))
    a.map()
    t.settle()
    eq((iconic(t, a), t.focus()), (False, a.id))
    message(t, a, "WM_CHANGE_STATE", 3)
    message(t, a, "_NET_ACTIVE_WINDOW", 1)
    eq((iconic(t, a), t.focus()), (False, a.id))
    message(t, a, "WM_CHANGE_STATE", 3)
    a.unmap()                                           # 隠れている間に、アプリが自分で閉じる
    t.root.send_event(event.UnmapNotify(event=t.root, window=a, from_configure=0),
                      event_mask=X.SubstructureRedirectMask | X.SubstructureNotifyMask)
    t.settle()
    eq((tray_count(t), a.query_tree().parent), (0, t.root))
    a.set_wm_hints(flags=Xutil.StateHint, initial_state=3)
    a.map()
    t.settle()
    eq((iconic(t, a), t.focus(), tray_count(t)), (True, b.id, 1))
    a.destroy()
    t.settle()
    eq(tray_count(t), 0)


@test()
def hide_many(t):
    """並べきれないときは、一番下のボタンから残りを選べる"""
    wins = [t.window(100, 60, f"w{i}", pos=(300, 200)) for i in range(16)]
    for _ in wins:
        t.key("Super_L", "h")
    n = tray_count(t)
    assert 1 < n < 16, n
    t.click(*tray_at(n - 1))
    mx, my, _, h = menu_rect(t)
    t.click(mx + 20, my + 10)                           # 残りの先頭
    eq([i for i, w in enumerate(wins) if not iconic(t, w)], [16 - n])
    eq(t.focus(), wins[16 - n].id)


@test()
def hide_switch(t):
    """Alt+Tab の一覧の最後に並び、選ぶと出る。並べて表示では動かない"""
    a, b, c = (t.window(150, 80, n, pos=(60 + i * 200, 300)) for i, n in enumerate("abc"))
    at = t.frame(c)
    t.key("Super_L", "h")                               # c
    t.key("Alt_L", "F3")
    t.key("Down")
    t.key("Return")
    eq(t.frame(c), at)
    t.key("Alt_L", "Shift_L", "Tab")
    eq((iconic(t, c), t.focus()), (False, c.id))
    m = t.window(80, 40, "m", dialog=c, pos=(480, 320))
    change_state(t, m, 1, "MODAL")
    t.key("Super_L", "h")                               # モーダルな子に遮られている親
    eq((iconic(t, c), iconic(t, m)), (True, True))
    t.key("Alt_L", "Shift_L", "Tab")
    eq((iconic(t, c), iconic(t, m), t.focus()), (False, False, m.id))


@test()
def hide_restart(t):
    """再起動の後も隠れたまま。終わるときは画面に出す"""
    b = t.window(100, 60, "b", pos=(500, 300))
    a = t.window(200, 100, "a", pos=(100, 200))
    at = t.frame(a)
    t.key("Super_L", "h")
    old = t.frame_window(b).id
    t.press_menu(22, 15, LOGO["再起動"])
    wait(lambda: t.frame_window(b).id not in (old, b.id), "再起動しない")
    t.settle(0.3)
    eq((iconic(t, a), t.focus(), tray_count(t)), (True, b.id, 1))
    t.click(*tray_at(0))
    eq((iconic(t, a), t.frame(a)), (False, at))
    t.key("Super_L", "h")
    t.wm.send_signal(signal.SIGTERM)
    eq(t.wm.wait(10), 0)
    t.wm = None
    eq(a.query_tree().parent, t.root)
    assert not iconic(t, a)


def desk_of(t, w):
    """w のある画面。画面に出ているかどうかと、いまの画面の番号が合うかも確かめる"""
    d = w.get_full_property(t.d.intern_atom("_NET_WM_DESKTOP"), Xatom.CARDINAL).value[0]
    shown = w.get_attributes().map_state == X.IsViewable
    eq(shown, d in (root_prop(t, "_NET_CURRENT_DESKTOP")[0], 0xFFFFFFFF))
    return d


def go_desk(t, key, *mods):
    t.key("Control_L", "Alt_L", *mods, key)


@test(1, 2)
def desks(t):
    """画面を切り替えると、その画面のウィンドウだけが出る。フォーカスも移る"""
    s = t.s
    eq((root_prop(t, "_NET_NUMBER_OF_DESKTOPS"), root_prop(t, "_NET_CURRENT_DESKTOP")), ([4], [0]))
    a = t.window(200, 100, "a", pos=(100 * s, 200 * s))
    at = t.frame(a)
    go_desk(t, "Right")
    eq((desk_of(t, a), root_prop(t, "_NET_CURRENT_DESKTOP")), (0, [1]))
    assert t.focus() != a.id
    b = t.window(200, 100, "b", pos=(300 * s, 200 * s))
    eq((desk_of(t, b), t.focus()), (1, b.id))
    go_desk(t, "Left")
    eq((desk_of(t, a), desk_of(t, b), t.focus(), t.frame(a)), (0, 1, a.id, at))
    go_desk(t, "Left")                                  # 端からは、反対の端へ
    eq(root_prop(t, "_NET_CURRENT_DESKTOP"), [3])
    for i, (x, y) in enumerate(((10, 100), (30, 100), (10, 113), (30, 113))):
        t.click(x * s, y * s)                           # 左端のアイコン
        eq(root_prop(t, "_NET_CURRENT_DESKTOP"), [i])
    t.click(30 * s, 100 * s)
    t.grab()
    eq([t.px(x * s, y * s) for x, y in ((5, 98), (25, 98), (5, 111), (25, 111))], [D, W, D, D])
    eq(t.focus(), b.id)
    go_desk(t, "Right", "Shift_L")                      # b と一緒に移る
    eq((desk_of(t, b), root_prop(t, "_NET_CURRENT_DESKTOP"), t.focus()), (2, [2], b.id))
    c = t.window(200, 100, "c", pos=(320 * s, 220 * s))
    go_desk(t, "Right")
    d = t.window(200, 100, "d", pos=(300 * s, 200 * s))
    go_desk(t, "Left")
    t.click(310 * s, 210 * s)
    eq(t.focus(), b.id)
    d.configure(stack_mode=X.Above)                     # 別の画面のものが、重なり順では前にある
    t.settle()
    go_desk(t, "Right", "Shift_L")                      # 移した先でも前に出る
    eq((t.focus(), t.stack(b, c, d)[-1]), (b.id, b))


@test()
def desks_family(t):
    """親子は一緒に移る。別の画面にある親の子は、親のところに開く"""
    a = t.window(200, 100, "a", pos=(100, 200))
    child = t.window(80, 40, "child", dialog=a, pos=(150, 220))
    go_desk(t, "Right", "Shift_L")
    eq((desk_of(t, a), desk_of(t, child), t.focus()), (1, 1, child.id))
    go_desk(t, "Left")
    b = t.window(100, 60, "b", pos=(400, 300))
    late = t.window(80, 40, "late", dialog=a, pos=(160, 230))
    eq((desk_of(t, late), root_prop(t, "_NET_CURRENT_DESKTOP"), t.focus()), (1, [0], b.id))
    b.set_wm_transient_for(a)                           # 関係ができたら、出ているほうにそろえる
    t.settle()
    eq([desk_of(t, w) for w in (a, child, late, b)], [0] * 4)
    x = t.window(100, 60, "x", pos=(500, 100))
    t.key("Super_L", "h")
    go_desk(t, "Right")
    y = t.window(100, 60, "y", pos=(500, 100))
    go_desk(t, "Right")
    x.set_wm_transient_for(y)                           # 隠したものが、別の画面のものの子になった
    t.settle()
    state = t.d.intern_atom("_NET_WM_STATE")
    eq((desk_of(t, x), tray_count(t)), (1, 0))
    assert t.d.intern_atom("_NET_WM_STATE_HIDDEN") not in x.get_full_property(state, Xatom.ATOM).value


@test()
def desks_requests(t):
    """アプリやパネルからの要求"""
    a = t.window(200, 100, "a", pos=(100, 200))
    b = t.window(200, 100, "b", pos=(400, 200))
    message(t, b, "_NET_WM_DESKTOP", 2)
    eq((desk_of(t, a), desk_of(t, b), t.focus()), (0, 2, a.id))
    b.configure(stack_mode=X.Above)                     # 前に出す要求だけでは、切り替わらない
    t.settle()
    eq((desk_of(t, b), t.focus()), (2, a.id))
    message(t, b, "_NET_ACTIVE_WINDOW", 1)
    eq((root_prop(t, "_NET_CURRENT_DESKTOP"), desk_of(t, a), t.focus()), ([2], 0, b.id))
    message(t, t.root, "_NET_CURRENT_DESKTOP", 0)
    eq((root_prop(t, "_NET_CURRENT_DESKTOP"), t.focus()), ([0], a.id))
    message(t, t.root, "_NET_CURRENT_DESKTOP", 9)
    message(t, a, "_NET_WM_DESKTOP", 9)
    eq((root_prop(t, "_NET_CURRENT_DESKTOP"), desk_of(t, a)), ([0], 0))
    message(t, a, "_NET_WM_DESKTOP", 0xFFFFFFFF)        # どの画面にも出す
    go_desk(t, "Right")
    eq((desk_of(t, a), t.focus()), (0xFFFFFFFF, a.id))
    e = t.window(100, 60, "e", pos=(500, 100))
    go_desk(t, "Left")
    eq(t.focus(), a.id)
    go_desk(t, "Right")                                 # 前にあるほうがアクティブになる
    eq(t.focus(), e.id)
    e.destroy()
    t.settle()
    c = t.root.create_window(10, 10, 100, 60, 0, X.CopyFromParent)
    c.change_property(t.d.intern_atom("_NET_WM_DESKTOP"), Xatom.CARDINAL, 32, [3])
    c.map()                                             # 開く画面の指定
    t.settle()
    eq((desk_of(t, c), t.focus()), (3, a.id))
    b.destroy()
    t.settle()
    eq(t.focus(), a.id)


@test()
def desks_monitor(t):
    """新しいウィンドウは、別の画面にあるもののモニターには合わせない"""
    for name, x, out in (("L", 0, "screen"), ("R", 384, "none")):
        subprocess.run(["xrandr", "--setmonitor", name, f"384/100x512/130+{x}+0", out], env=t.env(), check=True,
                       stdout=subprocess.DEVNULL)
    t.settle()
    t.window(100, 60, "right", pos=(500, 200))
    go_desk(t, "Right")
    assert t.frame(t.window(100, 60, "new"))[0] < 384


@test()
def desks_saved(t):
    """登録した画面を開き直すと、元の画面に、広げ方も同じで開く"""
    with tempfile.TemporaryDirectory() as tmp:
        os.mkdir(tmp + "/s-x-window")
        with open(tmp + "/s-x-window/settings", "w") as f:
            f.write("at-exit 1\n")
        state_home(t, tmp)
        go_desk(t, "Left")
        open_app(t, "clipboard")
        t.key("Super_L", "Right")
        eq(desk_of(t, app_window(t, "clipboard")), 3)
        open_app(t, "clock")
        message(t, app_window(t, "clock"), "_NET_WM_DESKTOP", 0xFFFFFFFF)
        go_desk(t, "Right")
        stop_wm(t)
        for p in t.procs:
            p.terminate()
        wait(lambda: not app_window(t, "clipboard"), "消えない")
        t.settle(0.3)
        t.start_wm()
        wait(lambda: app_window(t, "clipboard"), "開き直さない")
        t.settle(0.8)
        clip = app_window(t, "clipboard")
        eq((desk_of(t, clip), root_prop(t, "_NET_CURRENT_DESKTOP"), t.frame(clip)), (3, [0], (384, 0, 384, 512)))
        wait(lambda: app_window(t, "clock"), "開き直さない")
        t.settle(0.5)
        eq(desk_of(t, app_window(t, "clock")), 0xFFFFFFFF)


@test()
def desks_hidden(t):
    """隠したもののアイコンはどの画面にも出て、クリックすると、いまの画面に出る。Alt+Tab は、いまの画面のものだけ"""
    a = t.window(200, 100, "a", pos=(100, 200))
    t.key("Super_L", "h")
    go_desk(t, "Right")
    eq(tray_count(t), 1)
    t.click(*tray_at(0))
    eq((desk_of(t, a), t.focus()), (1, a.id))
    message(t, a, "WM_CHANGE_STATE", 3)
    go_desk(t, "Right")
    q = t.root.create_window(0, 0, 80, 40, 0, X.CopyFromParent)
    q.set_wm_transient_for(a)
    q.set_wm_hints(flags=Xutil.StateHint, initial_state=3)
    q.map()                                             # 隠した親の、隠れた子。親と同じ画面に置く
    t.settle()
    desk = t.d.intern_atom("_NET_WM_DESKTOP")
    eq([w.get_full_property(desk, Xatom.CARDINAL).value[0] for w in (a, q)], [1, 1])
    q.destroy()
    go_desk(t, "Left")
    t.click(*tray_at(0))
    message(t, a, "_NET_WM_DESKTOP", 0)
    b = t.window(200, 100, "b", pos=(300, 200))
    t.key("Alt_L", "Tab")
    eq((t.focus(), root_prop(t, "_NET_CURRENT_DESKTOP")), (b.id, [1]))
    message(t, a, "WM_CHANGE_STATE", 3)                 # 別の画面にあるものが、隠れる
    eq((iconic(t, a), tray_count(t), t.focus()), (True, 1, b.id))


@test()
def desks_restart(t):
    """再起動しても、同じ画面に残る。終わるときは、すべて出す"""
    a = t.window(200, 100, "a", pos=(100, 200))
    go_desk(t, "Right")
    b = t.window(200, 100, "b", pos=(300, 200))
    old = t.frame_window(b).id
    t.press_menu(22, 15, LOGO["再起動"])
    wait(lambda: t.frame_window(b).id not in (old, b.id), "再起動しない")
    t.settle(0.3)
    eq((desk_of(t, a), desk_of(t, b), tray_count(t), t.focus()), (0, 1, 0, b.id))
    t.wm.send_signal(signal.SIGTERM)
    eq(t.wm.wait(10), 0)
    t.wm = None
    eq([w.get_attributes().map_state for w in (a, b)], [X.IsViewable] * 2)


@test()
def desks_quiet_modal(t):
    """一部だけ隠したグループのモーダルが、アクティブにならずに開いたら、すべて出す"""
    leader = t.root.create_window(0, 0, 1, 1, 0, X.CopyFromParent)
    def make(title, modal=False):
        w = t.root.create_window(0, 0, 100, 60, 0, X.CopyFromParent)
        w.set_wm_name(title)
        w.set_wm_hints(flags=Xutil.WindowGroupHint, window_group=leader)
        if modal:
            w.change_property(t.d.intern_atom("_NET_WM_USER_TIME"), Xatom.CARDINAL, 32, [0])
            w.change_property(t.d.intern_atom("_NET_WM_STATE"), Xatom.ATOM, 32, [t.d.intern_atom("_NET_WM_STATE_MODAL")])
        w.map()
        t.settle()
        return w
    a, b = make("a"), make("b")
    t.key("Super_L", "h")
    eq((iconic(t, a), iconic(t, b)), (False, True))
    m = make("m", True)
    eq([iconic(t, w) for w in (a, b, m)], [False] * 3)


@test()
def hidden_start_clears_icons(t):
    """隠した状態で開いてアイコンが増えたときも、すぐ下のウィンドウのタイトルバーをつかめる"""
    a = t.window(100, 60, "a", pos=(-60, 126))
    eq(t.frame(a)[0], -60)
    b = t.root.create_window(0, 0, 100, 60, 0, X.CopyFromParent)
    b.set_wm_hints(flags=Xutil.StateHint, initial_state=3)
    b.map()
    t.settle()
    assert iconic(t, b)
    x, _, w, _ = t.frame(a)
    assert x + w >= 45 + 16, (x, w)


@test(1, 2)
def snap_keys(t):
    """Super と矢印で、左右の半分、全体、元の大きさにする"""
    s = t.s
    a = t.window(200, 100, "a", pos=(300, 200))
    at = t.frame(a)
    left, right, full = (0, 0, 384 * s, 512 * s), (384 * s, 0, 384 * s, 512 * s), (0, 0, 768 * s, 512 * s)
    for key, want, st in (("Left", left, "V"), ("Left", left, "V"), ("Right", right, "V"), ("Up", full, "VH"), ("Up", full, "VH"),
                          ("Left", left, "V"), ("Down", at, ""), ("Down", at, ""), ("Right", right, "V")):
        t.key("Super_L", key)
        eq((key, t.frame(a), filled(t, a)), (key, want, st))
    t.key("Alt_L", "F10")                               # 半分からは全体に広げ、もう一度で元に戻す
    eq(t.frame(a), full)
    t.key("Alt_L", "F10")
    eq(t.frame(a), at)
    f = t.window(200, 100, "fixed", fixed=True, pos=(300, 200))
    fat = t.frame(f)
    t.key("Super_L", "Left")                            # 大きさを変えられないものは、そのまま
    eq(t.frame(f), fat)


@test()
def snap_menu(t):
    """枠のメニューには、いまの状態のほかの 3 つが出る"""
    a = t.window(200, 100, "a", pos=(300, 200))
    at = t.frame(a)
    left, right, full = (0, 0, 384, 512), (384, 0, 384, 512), (0, 0, 768, 512)
    for row, want in ((1, left), (2, right), (1, full), (1, left), (0, at)):
        x, y, w, h = t.frame(a)
        t.press_menu(x + 200, y + 10, 16 * row + 10)
        eq(t.frame(a), want)


@test()
def snap_moved(t):
    """寄せてから動かしたものは、もう一度寄せると端に戻る。元に戻すと、最初の大きさになる"""
    a = t.window(200, 100, "a", pos=(300, 200))
    at = t.frame(a)
    t.key("Super_L", "Left")
    t.drag(100, 10, 200, 60)
    eq(t.frame(a), (100, 50, 384, 512))
    t.key("Super_L", "Left")
    eq(t.frame(a), (0, 0, 384, 512))
    t.drag(100, 10, 200, 60)
    t.key("Super_L", "Down")
    eq(t.frame(a), at)


@test()
def snap_limits(t):
    """最小や最大の大きさがあっても、右に寄せたものは右端にそろえる"""
    a = t.window(500, 100, "a", pos=(100, 200))
    a.set_wm_normal_hints(flags=Xutil.PMinSize, min_width=450, min_height=50)
    t.settle()
    t.key("Super_L", "Right")
    x, y, w, h = t.frame(a)
    eq((x + w, y, w > 450, h), (768, 0, True, 512))
    a.set_wm_normal_hints(flags=Xutil.PMinSize, min_width=900, min_height=50)
    t.settle()
    eq(t.frame(a), (0, 0, 902, 512))                    # 画面より広ければ、最大化と同じく左上を合わせる
    t.key("Super_L", "Down")
    a.set_wm_normal_hints(flags=0)
    b = t.window(200, 100, "b", pos=(100, 200))
    b.set_wm_normal_hints(flags=Xutil.PMaxSize, max_width=250, max_height=300)
    t.settle()
    t.key("Super_L", "Right")
    x, y, w, h = t.frame(b)
    eq((x + w, y, w), (768, 0, 252))
    m = t.d.intern_atom("_MOTIF_WM_HINTS")
    b.change_property(m, m, 32, [2, 0, 0, 0, 0])        # 枠がなくなっても、右端にそろえる
    t.settle()
    x, y, w, h = t.frame(b)
    eq((x + w, y, w), (768, 0, 250))


@test(1, 2)
def snap_drag(t):
    """画面の端までドラッグすると、破線が寄せる範囲になり、離すと寄せる。端から戻せば、ふつうに動かす"""
    s = t.s
    a = t.window(200 * s, 100 * s, "a", pos=(300 * s, 200 * s))
    x, y, w, h = at = t.frame(a)
    for px, py, want in ((0, 300, (0, 0, 384 * s, 512 * s)), (768 * s - 1, 300, (384 * s, 0, 384 * s, 512 * s)),
                         (400 * s, 0, (0, 0, 768 * s, 512 * s))):
        t.move(x + 60 * s, y + 10 * s)
        t.press()
        t.move(400 * s, 300 * s)
        t.move(px, py)
        g = t.root.query_tree().children[-1].get_geometry()
        eq((g.x, g.y, g.width, g.height), want)
        t.release()
        eq(t.frame(a), want)
        t.key("Super_L", "Down")
        eq(t.frame(a), at)
    t.move(x + 60 * s, y + 10 * s)
    t.press()
    t.move(0, 300 * s)
    t.move(x + 70 * s, y + 30 * s)
    t.release()
    eq((t.frame(a), filled(t, a)), ((x + 10 * s, y + 20 * s, w, h), ""))
    t.move(x + 70 * s, y + 30 * s)                      # 取り消せば、動かさない
    t.press()
    t.move(0, 300 * s)
    t.press(3)                                          # 右ボタンで取り消す
    t.release(3)
    t.release()
    eq(t.frame(a), (x + 10 * s, y + 20 * s, w, h))


@test()
def snap_drag_off(t):
    """snap-to-edges no なら、端までドラッグしても動かすだけ"""
    with tempfile.TemporaryDirectory() as tmp:
        with open(tmp + "/config", "w") as f:
            f.write("maximize-beside-icons no\nsnap-to-edges no\nbind Super+t tile\nbind Super+a arrange\n")
        u = Session(wm_args=["-config", tmp + "/config"])
        a = u.window(200, 100, "a", pos=(300, 200))
        x, y, w, h = u.frame(a)
        u.drag(x + 60, y + 10, 767, 300)
        eq(u.frame(a), (767 - 60, 290, w, h))
        u.key("Super_L", "t")                           # 並べる操作も、キーに割り当てられる
        eq(u.frame(a), (0, 0, 768, 512))
        a.configure(width=200, height=100)
        u.settle()
        u.key("Super_L", "a")
        eq(u.frame(a)[:2], (47, 25))
        u.close()


@test()
def snap_restart(t):
    """半分に寄せたものは、再起動しても、全画面表示から戻しても、半分のまま"""
    a = t.window(200, 100, "a", pos=(300, 200))
    at = t.frame(a)
    half = (384, 0, 384, 512)
    t.key("Super_L", "Right")
    t.key("Alt_L", "F11")
    eq(t.frame(a), (0, 0, 768, 512))
    t.key("Alt_L", "F11")
    eq((t.frame(a), filled(t, a)), (half, "V"))
    t.press_menu(22, 15, LOGO["再起動"])
    wait(lambda: t.frame_window(a).id != a.id and t.frame(a) == half, "再起動の後、半分に戻らない")
    t.settle(0.3)
    eq(filled(t, a), "V")
    t.key("Super_L", "Down")
    eq(t.frame(a), at)


@test()
def snap_two_monitors(t):
    """隣のモニターがある側の端では寄せない。寄せる先は、ポインターのあるモニター"""
    for name, x, out in (("L", 0, "screen"), ("R", 384, "none")):
        subprocess.run(["xrandr", "--setmonitor", name, f"384/100x512/130+{x}+0", out], env=t.env(), check=True,
                       stdout=subprocess.DEVNULL)
    t.settle()
    a = t.window(150, 100, "a", pos=(100, 200))
    x, y, w, h = at = t.frame(a)
    for edge in (383, 384):                             # 境目では、ふつうに動く
        t.drag(x + 60, y + 10, edge, 300)
        eq(t.frame(a), (edge - 60, 290, w, h))
        a.configure(x=100, y=200)
        t.settle()
        eq(t.frame(a), at)
    t.drag(x + 60, y + 10, 767, 300)
    eq(t.frame(a), (384 + 192, 0, 192, 512))
    t.key("Super_L", "Left")
    eq(t.frame(a), (384, 0, 192, 512))
    b = t.window(150, 100, "b", pos=(100, 200))
    c = t.window(150, 100, "c", pos=(120, 220))
    t.key("Alt_L", "F3")
    t.key("Down")
    t.key("Return")                                     # モニターごとに並べる
    eq([t.frame(w) for w in (a, b, c)], [(384, 0, 384, 512), (0, 256, 384, 256), (0, 0, 384, 256)])


@test()
def snap_saved(t):
    """半分に寄せたものは、登録した画面を開き直しても半分になる"""
    with tempfile.TemporaryDirectory() as tmp:
        os.mkdir(tmp + "/s-x-window")
        with open(tmp + "/s-x-window/settings", "w") as f:
            f.write("at-exit 1\n")
        state_home(t, tmp)
        open_app(t, "clipboard")
        clip = app_window(t, "clipboard")
        at = t.frame(clip)
        t.key("Super_L", "Right")
        half = t.frame(clip)
        eq(half, (384, 0, 384, 512))
        stop_wm(t)
        for p in t.procs:
            p.terminate()
        wait(lambda: not app_window(t, "clipboard"), "消えない")
        t.settle(0.3)
        t.start_wm()
        wait(lambda: app_window(t, "clipboard"), "開き直さない")
        t.settle(0.8)
        eq(t.frame(app_window(t, "clipboard")), half)
        t.key("Super_L", "Down")
        eq(t.frame(app_window(t, "clipboard")), at)


def saved_elsewhere(t, moved):
    """別のモニターへドラッグして寄せたものは、登録した画面を開き直しても、そのモニターに広がる"""
    for name, x, out in (("L", 0, "screen"), ("R", 384, "none")):
        subprocess.run(["xrandr", "--setmonitor", name, f"384/100x512/130+{x}+0", out], env=t.env(), check=True,
                       stdout=subprocess.DEVNULL)
    with tempfile.TemporaryDirectory() as tmp:
        os.mkdir(tmp + "/s-x-window")
        with open(tmp + "/s-x-window/settings", "w") as f:
            f.write("at-exit 1\n")
        state_home(t, tmp)
        open_app(t, "clipboard")
        clip = app_window(t, "clipboard")
        x, y, w, h = t.frame(clip)
        t.drag(x + 60, y + 10, 767, 300)
        half = t.frame(clip)
        assert half[0] >= 384 and half[3] == 512, half
        t.key("Super_L", "Down")
        eq(t.frame(clip), (x, y, w, h))                 # 登録するまでは、元のモニターに戻る
        t.drag(x + 60, y + 10, 767, 300)
        eq(t.frame(clip), half)
        if moved:                                       # 寄せた後で、そのモニターの中で動かしてある
            t.drag(half[0] + 60, 10, half[0] + 40, 40)
            eq(t.frame(clip)[:2], (half[0] - 20, 30))
        stop_wm(t)
        for p in t.procs:
            p.terminate()
        wait(lambda: not app_window(t, "clipboard"), "消えない")
        t.settle(0.3)
        t.start_wm()
        wait(lambda: app_window(t, "clipboard"), "開き直さない")
        t.settle(0.8)
        eq(t.frame(app_window(t, "clipboard")), half)
        t.key("Super_L", "Down")
        nx, _, nw, nh = t.frame(app_window(t, "clipboard"))
        eq((nx >= 384, nw, nh), (True, w, h))


@test()
def snap_saved_elsewhere(t):
    saved_elsewhere(t, False)


@test()
def snap_saved_moved(t):
    saved_elsewhere(t, True)


@test()
def snap_saved_smaller(t):
    """寄せた先のモニターの 2 倍より大きいウィンドウも、登録した画面を開き直すと、そのモニターに広がる"""
    for name, x, mw, out in (("L", 0, 168, "screen"), ("R", 168, 600, "none")):
        subprocess.run(["xrandr", "--setmonitor", name, f"{mw}/100x512/130+{x}+0", out], env=t.env(), check=True,
                       stdout=subprocess.DEVNULL)
    with tempfile.TemporaryDirectory() as tmp:
        os.mkdir(tmp + "/s-x-window")
        with open(tmp + "/s-x-window/settings", "w") as f:
            f.write("at-exit 1\n")
        state_home(t, tmp)
        open_app(t, "clipboard")
        clip = app_window(t, "clipboard")
        clip.configure(x=200, y=100, width=500, height=200)
        t.settle()
        x, y, w, h = t.frame(clip)
        assert x >= 168 and w >= 500, (x, w)
        t.drag(x + 100, y + 10, 0, 300)
        half = t.frame(clip)
        eq((half[0], half[3]), (0, 512))
        stop_wm(t)
        for p in t.procs:
            p.terminate()
        wait(lambda: not app_window(t, "clipboard"), "消えない")
        t.settle(0.3)
        t.start_wm()
        wait(lambda: app_window(t, "clipboard"), "開き直さない")
        t.settle(0.8)
        eq(t.frame(app_window(t, "clipboard")), half)


@test()
def snap_saved_stacked(t):
    """上下のモニターの境目をまたぐウィンドウを、上のモニターに寄せて登録すると、上に開き直す"""
    for name, y, out in (("T", 0, "screen"), ("B", 256, "none")):
        subprocess.run(["xrandr", "--setmonitor", name, f"768/200x256/65+0+{y}", out], env=t.env(), check=True,
                       stdout=subprocess.DEVNULL)
    with tempfile.TemporaryDirectory() as tmp:
        os.mkdir(tmp + "/s-x-window")
        with open(tmp + "/s-x-window/settings", "w") as f:
            f.write("at-exit 1\n")
        state_home(t, tmp)
        open_app(t, "clipboard")
        clip = app_window(t, "clipboard")
        _, _, _, h = t.frame(clip)
        inner = clip.get_geometry().height
        y = 256 - inner // 2 - (h - inner) // 4         # 中身の中央は上、枠の中央は下のモニターにある
        clip.configure(x=300, y=y)
        t.settle()
        eq(t.frame(clip)[1], y)
        assert y + inner // 2 < 256 <= y + h // 2, (y, inner, h)
        t.drag(400, y + 10, 0, 100)
        eq(t.frame(clip), (0, 0, 384, 256))
        stop_wm(t)
        for p in t.procs:
            p.terminate()
        wait(lambda: not app_window(t, "clipboard"), "消えない")
        t.settle(0.3)
        t.start_wm()
        wait(lambda: app_window(t, "clipboard"), "開き直さない")
        t.settle(0.8)
        eq(t.frame(app_window(t, "clipboard")), (0, 0, 384, 256))


@test()
def snap_gap(t):
    """モニターの間が空いているところでは、寄せない"""
    for name, x, out in (("L", 0, "screen"), ("R", 468, "none")):
        subprocess.run(["xrandr", "--setmonitor", name, f"300/100x512/130+{x}+0", out], env=t.env(), check=True,
                       stdout=subprocess.DEVNULL)
    t.settle()
    a = t.window(150, 100, "a", pos=(100, 200))
    x, y, w, h = t.frame(a)
    t.drag(x + 60, y + 10, 340, 300)
    eq(t.frame(a)[2:], (w, h))
    a.configure(x=100, y=200)
    t.settle()
    t.drag(x + 60, y + 10, 299, 300)                    # 空いている側の端でも、モニターの中なら寄せる
    eq(t.frame(a), (150, 0, 150, 512))


@test()
def snap_app_maximizes(t):
    """半分に寄せたものを、アプリが最大化すると全体に広がり、やめると元の大きさに戻る"""
    a = t.window(200, 100, "a", pos=(300, 200))
    at = t.frame(a)
    t.key("Super_L", "Left")
    left, full = ((0, 0, 384, 512), "V"), ((0, 0, 768, 512), "VH")
    for how, names, want in ((2, MAX, full), (0, MAX, (at, "")), (1, MAX, full), (0, MAX, (at, "")),
                             (1, MAX[1:], left), (2, MAX[1:], (at, "")), (0, MAX[1:], (at, "")),
                             (0, MAX[:1], left), (1, MAX[:1], full), (2, MAX[:1], full)):
        if filled(t, a) != "V":
            t.key("Super_L", "Left")
        eq((t.frame(a), filled(t, a)), left)
        change_state(t, a, how, *names)
        eq((how, names, (t.frame(a), filled(t, a))), (how, names, want))
        if want[1] == "VH":
            change_state(t, a, 0, *MAX)
            eq((t.frame(a), filled(t, a)), (at, ""))

@test()
def tile(t):
    """「並べて表示」は、サイズを変えられるウィンドウを、手前のものから敷き詰める"""
    def go():
        t.key("Alt_L", "F3")                            # 背景のメニュー
        t.key("Down")
        t.key("Return")
    a = t.window(200, 100, "a", pos=(300, 200))
    t.key("Super_L", "Left")                            # 広げていたものも、一緒に並べる
    go()
    eq((t.frame(a), filled(t, a)), ((0, 0, 768, 512), ""))
    b = t.window(200, 100, "b", pos=(100, 200))
    fixed = t.window(100, 60, "fixed", fixed=True, pos=(500, 300))
    fat = t.frame(fixed)
    child = t.window(80, 40, "child", dialog=b, pos=(10, 100))
    go()
    eq([t.frame(b), t.frame(a), t.frame(fixed)], [(0, 0, 384, 512), (384, 0, 384, 512), fat])
    x, y, w, h = t.frame(child)
    eq((x, y), ((384 - w) // 2, (512 - h) // 2))        # 子は、親の中央に移る
    t.drag(x + 40, y + 10, x + 90, y + 60)
    assert t.frame(child)[:2] != (x, y)
    go()
    eq(t.frame(child)[:2], (x, y))                      # 親が動かなくても、子は中央に戻る
    t.click(x + 40, y + 10)
    t.drag(x + 40, y + 10, x + 90, y + 60)
    t.key("Alt_L", "F11")
    eq(t.frame(child), (0, 0, 768, 512))
    go()                                                # 全画面表示の子も、やめると中央にある
    t.key("Alt_L", "F11")
    eq(t.frame(child), (x, y, w, h))
    child.destroy()
    fixed.destroy()
    t.settle()
    c = t.window(200, 100, "c", pos=(100, 200))
    go()
    eq(t.frame(c), (0, 0, 384, 512))
    eq({t.frame(a), t.frame(b)}, {(384, 0, 384, 256), (384, 256, 384, 256)})
    for i in range(2):
        t.window(200, 100, f"n{i}", pos=(100, 200))
    go()
    eq(t.frame(c), (256, 256, 256, 256))                # 5 枚なら 3 列。手前から 3 枚目


@test(1, 2)
def screenshot(t):
    """見た目を確かめるための画面。SXW_SHOT に保存先を指定したときだけ残す"""
    if not os.environ.get("SXW_SHOT"):
        return
    s = t.s
    font = ["-fa", "Noto Sans Mono CJK JP", "-fs", str(9 * s)] if s > 1 else ["-fn", "fixed"]
    t.run("xterm", *font, "-T", "日本語の端末", "-geometry", "80x16", "-bg", "#deeeee", "-fg", "#030303", "-e",
          "ls -la /; sleep 99")
    time.sleep(1.5)
    t.run("xcalc")
    time.sleep(1)
    t.press_menu(22, 15, 10)
    time.sleep(1)
    t.move(500 * s, 400 * s)
    t.press(3)
    t.settle()
    t.save(f"{os.environ['SXW_SHOT']}-{s}.png")
    t.move(0, 0)
    t.release(3)


def main():
    want = sys.argv[2:]
    here = os.getcwd()
    os.chdir(tempfile.tempdir)  # 画面の登録は、作業ディレクトリと PWD も調べる
    os.environ["PWD"] = tempfile.tempdir
    failed = 0
    part, parts = map(int, os.environ.get("SHARD", "0/1").split("/"))  # 分けて並行に実行するとき
    for name, f, s in TESTS[part::parts]:
        if want and not any(w in name for w in want):
            continue
        t = None
        try:
            t = Session(scale=s, size=f"{768 * s}x{512 * s}")
            f(t)
            t.close()
            print("ok  ", name)
        except Exception:
            failed += 1
            print("FAIL", name)
            traceback.print_exc()
            if t:
                for f in (lambda: t.save(f"{here}/build/fail-{name}.png"), t.close):
                    try:
                        f()
                    except Exception as e:
                        print("   ", e)
    print("失敗:", failed)
    sys.exit(failed > 0)


if __name__ == "__main__":
    main()
