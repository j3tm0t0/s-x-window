#!/usr/bin/env python3
"""画面のない Wayland の中で s-x-window-wayland を動かし、foot などのアプリを操作して調べる。
使い方: wayland.py <s-x-window-wayland のパス> <wl-input のパス> [試験の名前...]"""
import os
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import traceback

from PIL import Image

WM, INPUT = map(os.path.abspath, sys.argv[1:3])
WHITE, FOOT = (0xDE, 0xEE, 0xEE), (0x24, 0x24, 0x24)
TESTS = []


def test(f):
    TESTS.append(f)
    return f


def wait(cond, what, t=10):
    end = time.time() + t
    while time.time() < end:
        v = cond()
        if v:
            return v
        time.sleep(0.05)
    raise AssertionError(what)


class Session:
    def __init__(self, *args, outputs=1, conf="", suspend=True):
        self.home = tempfile.mkdtemp(prefix="sxw-wl-")
        self.run_dir = self.home + "/run"
        os.mkdir(self.run_dir, 0o700)
        os.makedirs(self.home + "/.config/s-x-window")
        with open(self.home + "/.config/s-x-window/config", "w") as f:
            f.write(f"startup echo $DISPLAY > {self.home}/display\n{conf}\n")
        drop = ("DISPLAY", "WAYLAND_DISPLAY", "DBUS_SESSION_BUS_ADDRESS", "XDG_CONFIG_HOME", "XDG_STATE_HOME", "XDG_CACHE_HOME",
                "XDG_DATA_HOME", "GDK_BACKEND", "QT_QPA_PLATFORM")
        self.env = {k: v for k, v in os.environ.items() if k not in drop}
        self.env.update(HOME=self.home, XDG_RUNTIME_DIR=self.run_dir, WLR_BACKENDS="headless", WLR_RENDERER="pixman", SHELL="/bin/sh",
                        WLR_HEADLESS_OUTPUTS=str(outputs), XKB_DEFAULT_LAYOUT="us", LC_ALL="C.UTF-8")
        self.env["ASAN_OPTIONS"] = "detect_leaks=0:" + os.environ.get("ASAN_OPTIONS", "")
        # 動かしている機械をスリープさせず、logind の電源ボタンの処理も止めない
        os.mkdir(self.home + "/bin")
        for name, body in (("systemctl", "exit 0"), ("systemd-inhibit", 'while [ "${1#--}" != "$1" ]; do shift; done\nexec "$@"')):
            with open(f"{self.home}/bin/{name}", "w") as f:
                f.write(f"#!/bin/sh\n{body}\n")
            os.chmod(f"{self.home}/bin/{name}", 0o755)
        with open(self.home + "/state", "w") as f:
            f.write("freeze mem\n" if suspend else "\n")
        self.env.update(PATH=self.home + "/bin:" + self.env["PATH"], SXW_POWER_STATE=self.home + "/state")
        self.kids = []
        self.log = open(self.home + "/log", "w+")
        self.wm = subprocess.Popen([WM, *args], env=self.env, stdout=self.log, stderr=self.log)
        self.env["WAYLAND_DISPLAY"] = "wayland-0"
        wait(lambda: self.read("display").strip(), "起動しない")
        self.env["DISPLAY"] = self.read("display").strip()

    def read(self, name):
        try:
            with open(f"{self.home}/{name}") as f:
                return f.read()
        except FileNotFoundError:
            return ""

    def spawn(self, *cmd):
        p = subprocess.Popen(cmd, env=self.env, cwd=self.home, stdout=self.log, stderr=self.log)
        self.kids.append(p)
        return p

    def foot(self, name):
        """大きさを NAME.size に、入力された行を NAME.in に書く端末"""
        script = (f"(while :; do stty size < /dev/tty > {name}.tmp; mv {name}.tmp {name}.size; sleep 0.2; done) & "
                  f"exec cat >> {name}.in")
        p = self.spawn("foot", "-o", "colors.background=242424", "-o", "font=Liberation Mono:size=8", "-W", "60x15", "-T", name, "bash", "-c", script)
        wait(lambda: self.read(name + ".size"), f"{name} が開かない")
        time.sleep(0.5)
        return p

    def size(self, name):
        return tuple(map(int, self.read(name + ".size").split()))

    def input(self, *ops):
        subprocess.run([INPUT, *map(str, ops)], env=self.env, check=True, timeout=30)

    def combo(self, *keys):
        ops = [x for k in keys[:-1] for x in ("press", k)] + ["key", keys[-1]] + [x for k in reversed(keys[:-1]) for x in ("release", k)]
        self.input(*ops)

    def grab(self):
        subprocess.run(["grim", self.home + "/shot.png"], env=self.env, check=True, timeout=10)
        return Image.open(self.home + "/shot.png").convert("RGB")

    def px(self, x, y):
        return self.grab().getpixel((x, y))

    def close(self):
        self.wm.send_signal(signal.SIGTERM)
        code = self.wm.wait(10)
        for p in self.kids:
            p.terminate()
        self.log.seek(0)
        text = self.log.read()
        assert code == 0, f"終了コード {code}\n{text}"
        assert "Sanitizer" not in text and "runtime error" not in text, text
        shutil.rmtree(self.home, True)

    def abandon(self):
        self.log.seek(0)
        print(self.log.read()[-3000:])
        if self.wm.poll() is None:
            self.wm.kill()
        for p in self.kids:
            p.kill()


@test
def frame(t):
    """foot に枠が付き、キー入力が届く"""
    t.foot("a")
    im = t.grab()
    assert im.getpixel((47, 26)) == (3, 3, 3), im.getpixel((47, 26))    # 枠の左上の角
    assert im.getpixel((120, 38)) == WHITE, im.getpixel((120, 38))      # 前にあるウィンドウの題名
    assert im.getpixel((300, 200)) == FOOT, im.getpixel((300, 200))
    t.input("key", "o", "key", "k", "key", "enter")
    wait(lambda: t.read("a.in") == "ok\n", f"入力が届かない: {t.read('a.in')!r}")


@test
def resize(t):
    """最大化、半分、全画面、元の大きさ、ドラッグでの変更が、端末の行と桁に伝わる"""
    t.foot("a")
    first = (15, 60)
    wait(lambda: t.size("a") == first, "foot -W のとおりの大きさにならない")
    for on, off in ((("alt", "F10"),) * 2, (("super", "left"), ("super", "down")), (("alt", "F11"),) * 2):
        t.combo(*on)
        wait(lambda: t.size("a")[0] > 40, f"{on} で大きくならない")
        t.combo(*off)
        wait(lambda: t.size("a") == first, f"{off} で戻らない: {t.size('a')}")
    t.input("move", 405, 251, "down", "left", "move", 500, 300, "move", 700, 500, "up", "left")
    wait(lambda: t.size("a")[0] > 25 and t.size("a")[1] > 90, f"ドラッグで変わらない: {t.size('a')}")


@test
def move(t):
    """題名のドラッグで動き、後ろのウィンドウのクリックで前に出て、そのクリックもアプリに届く"""
    t.foot("a")
    t.foot("b")
    t.input("move", 200, 37, "down", "left", "move", 300, 100, "move", 700, 400, "up", "left")
    wait(lambda: t.px(700, 500) == FOOT, "動かない")
    t.input("key", "a", "key", "enter", "move", 200, 150, "click", "left", "key", "b", "key", "enter")
    wait(lambda: t.read("a.in") == "a\n" and t.read("b.in") == "b\n", "クリックしたウィンドウに入力が移らない")


@test
def switch(t):
    """Alt+Tab、隠す、画面の切り替え"""
    t.foot("a")
    t.foot("b")
    t.combo("alt", "tab")
    t.input("key", "1", "key", "enter")
    wait(lambda: t.read("a.in") == "1\n", "Alt+Tab で替わらない")
    t.combo("super", "h")
    t.input("key", "2", "key", "enter")
    wait(lambda: t.read("b.in") == "2\n", "隠した後、次のウィンドウに入力が移らない")
    t.combo("super", "shift", "h")
    t.input("key", "3", "key", "enter")
    wait(lambda: t.read("a.in") == "1\n3\n", "隠したウィンドウが戻らない")
    p = t.kids[0]
    t.combo("alt", "F4")
    assert p.wait(5) is not None


@test
def restart(t):
    """「再起動」しても、アプリは開いたまま"""
    p = t.foot("a")
    before = t.px(150, 25)
    t.input("move", 20, 15, "click", "right", "sleep", 300)
    assert t.px(150, 25) != before, "メニューが開かない"
    t.input("key", "up", "key", "up", "key", "enter", "sleep", 500, "key", "x", "key", "enter")
    wait(lambda: t.read("a.in") == "x\n", "再起動の後に入力できない")
    assert p.poll() is None


@test
def rescale(t):
    """アプリを開いたまま app-scale を変えて「再起動」すると、枠だけが大きくなる"""
    p = t.foot("a")
    with open(t.home + "/.config/s-x-window/config", "w") as f:
        f.write("scale 2\napp-scale 1\n")
    t.input("move", 20, 15, "click", "right", "sleep", 300, "key", "up", "key", "up", "key", "enter", "sleep", 800)
    im = t.grab()
    assert im.getpixel((88, 20)) == (3, 3, 3), "アイコンが 2 倍にならない"
    assert p.poll() is None and t.size("a") == (15, 60), t.size("a")
    t.input("key", "x", "key", "enter")
    wait(lambda: t.read("a.in") == "x\n", "入力が届かない")
    im.save(os.environ.get("SXW_SHOT", "/dev/null"), "PNG")


@test
def quits(t):
    """「終了」から「ログアウト」で終わる"""
    t.foot("a")
    t.input("move", 20, 15, "click", "right", "sleep", 200, "key", "up", "key", "enter", "sleep", 500, "key", "down", "key", "enter")
    assert t.wm.wait(10) == 0


@test
def xwayland(t):
    """付属アプリを Xwayland で開き、クリップボードを Wayland のアプリとやり取りする"""
    t.spawn(os.path.dirname(WM) + "/s-x-window", "-app", "edit")
    wait(lambda: t.px(120, 38) == WHITE, "文書編集が開かない")
    time.sleep(0.5)
    subprocess.run(["wl-copy", "-n", "hello"], env=t.env, check=True, timeout=5)
    time.sleep(0.3)
    t.combo("ctrl", "v")
    t.input("key", "1", "sleep", 300)
    t.combo("ctrl", "a")
    t.combo("ctrl", "c")
    def paste():
        r = subprocess.run(["timeout", "2", "wl-paste", "-n"], env=t.env, capture_output=True)
        return r.stdout == b"hello1"
    wait(paste, "クリップボードを受け渡せない")


@test
def lock(t):
    """ロックしている間、キーはアプリに届かない。ロックのプログラムが落ちても解除されない"""
    t.foot("a")
    p = t.spawn("swaylock", "-c", "204020")
    wait(lambda: t.px(300, 200) == (0x20, 0x40, 0x20), "ロックしない")
    im = t.grab()
    assert any(im.getpixel((640, y)) != (0x20, 0x40, 0x20) for y in range(520, 560)), "パスワードの案内が出ない"
    im.save(os.environ.get("SXW_SHOT", "/dev/null"), "PNG")
    t.input("key", "z", "key", "enter")
    p.kill()
    wait(lambda: t.px(300, 200) == (0, 0, 0), "ロックのプログラムが落ちると、画面が見える")
    t.input("key", "z", "key", "enter")
    p = t.spawn("swaylock", "-c", "204020")
    wait(lambda: t.px(300, 200) == (0x20, 0x40, 0x20), "もう一度ロックできない")
    p.send_signal(signal.SIGUSR1)
    wait(lambda: t.px(300, 200) == FOOT, "解除できない")
    t.input("key", "y", "key", "enter")
    wait(lambda: t.read("a.in"), "解除した後に入力できない")
    assert t.read("a.in") == "y\n", t.read("a.in")


@test
def blank(t):
    """スリープできない機械の電源ボタンは、画面をロックして消す。点けた操作は捨てる"""
    def lit():
        out = subprocess.run(["wlopm"], env=t.env, check=True, capture_output=True, text=True, timeout=10).stdout
        return [line.split()[-1] for line in out.splitlines()]

    os.makedirs(t.home + "/.config/swaylock")
    with open(t.home + "/.config/swaylock/config", "w") as f:
        f.write("color=204020\n")
    t.foot("a")
    size = t.size("a")
    assert lit() == ["on", "on"], lit()
    t.input("key", "power")
    wait(lambda: lit() == ["off", "off"], "画面を消さない")
    time.sleep(1)
    t.input("key", "z")
    wait(lambda: lit() == ["on", "on"], "キーで点かない")
    wait(lambda: t.px(300, 200) == (0x20, 0x40, 0x20), "ロックしていない")
    t.input("key", "power")
    wait(lambda: lit() == ["off", "off"], "ロックしている間の電源ボタンで消さない")
    time.sleep(1)
    t.input("move", 300, 200)
    wait(lambda: lit() == ["on", "on"], "ポインターを動かしても点かない")
    subprocess.run(["pkill", "-USR1", "-P", str(t.wm.pid), "-x", "swaylock"], check=True)
    wait(lambda: t.px(300, 200) == FOOT, "解除できない")
    t.input("key", "y", "key", "enter")
    wait(lambda: t.read("a.in"), "解除した後に入力できない")
    assert t.read("a.in") == "y\n", t.read("a.in")
    assert t.size("a") == size, "ウィンドウの大きさが変わった"


blank.session = {"outputs": 2, "suspend": False}


@test
def app_scale(t):
    """app-scale 1 では、枠だけが 2 倍になり、アプリは等倍のまま"""
    t.foot("a")
    im = t.grab()
    assert im.getpixel((30, 30)) != im.getpixel((200, 200)) and im.getpixel((94, 53)) == im.getpixel((95, 54)) == (3, 3, 3)
    wait(lambda: t.size("a") == (15, 60), "文字の数が変わる")
    assert im.getpixel((240, 76)) == WHITE, im.getpixel((240, 76))
    assert im.getpixel((96 + 300, 200)) == FOOT     # 60 桁が 360〜420 ドットに収まる
    assert im.getpixel((96 + 500, 200)) != FOOT, "アプリまで拡大している"
    t.input("key", "x", "key", "enter")
    wait(lambda: t.read("a.in") == "x\n", "入力が届かない")


app_scale.session = {"conf": "scale 2\napp-scale 1"}


def main():
    want, failed = sys.argv[3:], 0
    for f in TESTS:
        if want and f.__name__ not in want:
            continue
        t = None
        try:
            t = Session(**getattr(f, "session", {}))
            f(t)
            if t.wm.poll() is None:
                t.close()
            print("ok  ", f.__name__, flush=True)
        except Exception:
            failed += 1
            print("FAIL", f.__name__)
            traceback.print_exc()
            if t:
                t.abandon()
    print("失敗:", failed)
    sys.exit(failed > 0)


main()
