/* コントロールパネル。設定ごとに、デスクトップ環境の設定アプリか付属アプリを開く */
#define _GNU_SOURCE
#include "sxw.h"
#include <X11/keysym.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define COLS 6
#define PITCH_X 46
#define PITCH_Y 42
#define PW 294
#define PH 116

static const struct {
    const char *name;
    const char *own, *arg;              /* 付属アプリ */
    const char *cmd[5];                 /* なければ、先頭から探して最初に見つかったもの */
} setting[] = {
    {"画面", NULL, NULL, {"gnome-control-center display", "xfce4-display-settings", "lxqt-config-monitor", "arandr"}},
    {"キーボード", NULL, NULL, {"gnome-control-center keyboard", "xfce4-keyboard-settings", "lxqt-config-input"}},
    {"マウスとタッチパッド", NULL, NULL, {"gnome-control-center mouse", "xfce4-mouse-settings", "lxqt-config-input"}},
    {"日付と時刻", NULL, NULL, {"gnome-control-center system", "time-admin"}},
    {"音", NULL, NULL, {"gnome-control-center sound", "pavucontrol", "pavucontrol-qt"}},
    {"プリンタ", NULL, NULL, {"gnome-control-center printers", "system-config-printer"}},
    {"ネットワーク", NULL, NULL, {"gnome-control-center network", "nm-connection-editor"}},
    {"Bluetooth", NULL, NULL, {"gnome-control-center bluetooth", "blueman-manager"}},
    {"電源", NULL, NULL, {"gnome-control-center power", "xfce4-power-manager-settings", "lxqt-config-powermanagement"}},
    {"日本語入力", NULL, NULL, {"fcitx5-configtool", "ibus-setup", "fcitx-configtool"}},
    {"スタート画面設定", "startscreen", NULL, {NULL}},
    {"S-X-Window の設定ファイル", "edit", "config", {NULL}},
};
#define N (int)(sizeof setting / sizeof *setting)

static Window win;
static int down = -1, held = -1, at;    /* at: 名前を出しているもの */

static Rect button_at(int i) { return (Rect){12 + i % COLS * PITCH_X, 10 + i / COLS * PITCH_Y, 38, 36}; }

/* 絵は 28×26 の範囲に描く */
static void frame(Canvas *v, int x0, int y0, int x1, int y1, enum color c)
{
    fill(v, x0, y0, x1, y1, K);
    fill(v, x0 + 1, y0 + 1, x1 - 1, y1 - 1, c);
}

static void slope(Canvas *v, int x, int y, int n, int dx, enum color c)
{
    for (int i = 0; i < n; i++) fill(v, x + dx * i, y + i, x + dx * i + 1, y + i, c);
}

static void picture(Canvas *v, int i, int x, int y)
{
    switch (i) {
    case 0:
        frame(v, x + 2, y + 1, x + 25, y + 18, W);
        frame(v, x + 5, y + 4, x + 22, y + 15, K);
        fill(v, x + 7, y + 6, x + 12, y + 6, G);
        frame(v, x + 8, y + 19, x + 19, y + 24, D);
        break;
    case 1:
        frame(v, x, y + 6, x + 27, y + 21, W);
        for (int r = 0; r < 3; r++)
            for (int c = 0; c < 8; c++) fill(v, x + 3 + 3 * c - r % 2, y + 9 + 3 * r, x + 4 + 3 * c - r % 2, y + 10 + 3 * r, K);
        fill(v, x + 8, y + 18, x + 19, y + 19, K);
        break;
    case 2:
        fill(v, x + 13, y, x + 13, y + 7, K);
        frame(v, x + 6, y + 7, x + 21, y + 25, W);
        fill(v, x + 7, y + 14, x + 20, y + 14, K);
        fill(v, x + 13, y + 8, x + 13, y + 14, K);
        fill(v, x + 8, y + 9, x + 11, y + 12, D);
        break;
    case 3:
        frame(v, x + 1, y + 3, x + 26, y + 24, W);
        fill(v, x + 2, y + 4, x + 25, y + 8, D);
        fill(v, x + 7, y + 1, x + 8, y + 5, K);
        fill(v, x + 19, y + 1, x + 20, y + 5, K);
        for (int r = 0; r < 3; r++)
            for (int c = 0; c < 5; c++) fill(v, x + 4 + 4 * c, y + 11 + 4 * r, x + 6 + 4 * c, y + 12 + 4 * r, r == 1 && c == 2 ? G : K);
        break;
    case 4:
        frame(v, x + 2, y + 9, x + 8, y + 17, D);
        for (int j = 0; j < 7; j++) fill(v, x + 8 + j, y + 9 - j, x + 8 + j, y + 17 + j, j == 6 ? K : W);
        slope(v, x + 8, y + 17, 7, 1, K);
        for (int j = 0; j < 7; j++) fill(v, x + 8 + j, y + 9 - j, x + 9 + j, y + 9 - j, K);
        fill(v, x + 18, y + 10, x + 18, y + 16, K);
        fill(v, x + 22, y + 7, x + 22, y + 19, K);
        fill(v, x + 26, y + 4, x + 26, y + 22, K);
        break;
    case 5:
        frame(v, x + 7, y + 1, x + 20, y + 11, W);
        frame(v, x + 1, y + 9, x + 26, y + 19, D);
        fill(v, x + 21, y + 12, x + 23, y + 13, G);
        frame(v, x + 6, y + 15, x + 21, y + 25, W);
        for (int j = 0; j < 3; j++) fill(v, x + 9, y + 17 + 2 * j, x + 18, y + 17 + 2 * j, D);
        break;
    case 6:
        frame(v, x + 9, y + 1, x + 18, y + 8, W);
        fill(v, x + 13, y + 9, x + 14, y + 17, K);
        fill(v, x + 4, y + 13, x + 23, y + 13, K);
        fill(v, x + 4, y + 13, x + 4, y + 17, K);
        fill(v, x + 23, y + 13, x + 23, y + 17, K);
        for (int j = 0; j < 3; j++) frame(v, x + 10 * j, y + 17, x + 7 + 10 * j, y + 24, j == 1 ? G : W);
        break;
    case 7:
        fill(v, x + 6, y + 1, x + 21, y + 25, K);
        fill(v, x + 7, y, x + 20, y + 26, K);
        fill(v, x + 13, y + 3, x + 14, y + 23, W);
        slope(v, x + 14, y + 3, 5, 1, W);
        slope(v, x + 18, y + 8, 10, -1, W);
        slope(v, x + 9, y + 8, 10, 1, W);
        slope(v, x + 18, y + 18, 5, -1, W);
        break;
    case 8:
        frame(v, x + 1, y + 7, x + 23, y + 20, W);
        fill(v, x + 24, y + 11, x + 26, y + 16, K);
        fill(v, x + 4, y + 10, x + 15, y + 17, G);
        fill(v, x + 9, y + 10, x + 9, y + 17, K);
        break;
    case 9:
        frame(v, x + 3, y + 2, x + 24, y + 23, W);
        text(v, x + 8, y + 7, 12, "あ", K);
        break;
    case 10:
        frame(v, x + 1, y + 2, x + 26, y + 23, D);
        frame(v, x + 4, y + 5, x + 16, y + 14, W);
        fill(v, x + 5, y + 6, x + 15, y + 7, K);
        frame(v, x + 11, y + 11, x + 23, y + 20, W);
        fill(v, x + 12, y + 12, x + 22, y + 13, K);
        break;
    case 11:
        frame(v, x + 4, y, x + 23, y + 25, W);
        for (int j = 0; j < 4; j++) {
            fill(v, x + 7, y + 4 + 5 * j, x + 9, y + 6 + 5 * j, j == 1 ? G : D);
            fill(v, x + 11, y + 5 + 5 * j, x + 20, y + 5 + 5 * j, K);
        }
        break;
    }
}

static void redraw(void)
{
    Canvas v = canvas_new(PW, PH, L);
    app_groove(&v, 4, 4, PW - 5, 94);
    for (int i = 0; i < N; i++) {
        Rect b = button_at(i);
        bool p = i == down;
        int x1 = b.x + b.w - 1, y1 = b.y + b.h - 1;
        fill(&v, b.x, b.y, x1, y1, K);
        fill(&v, b.x, b.y, x1 - 1, y1 - 1, p ? D : W);
        fill(&v, b.x + 1, b.y + 1, x1 - 1, y1 - 1, p ? L : D);
        fill(&v, b.x + 1, b.y + 1, x1 - 2, y1 - 2, L);
        picture(&v, i, b.x + 4 + p, b.y + 4 + p);
        if (i == at) {  /* いま選んでいるもの */
            for (int x = b.x + 2; x < x1 - 1; x += 2) dot(&v, x, b.y + 2, K), dot(&v, x, y1 - 3, K);
            for (int y = b.y + 2; y < y1 - 2; y += 2) dot(&v, b.x + 2, y, K), dot(&v, x1 - 3, y, K);
        }
    }
    app_text(&v, 10, 99, setting[at].name);
    blit(&v, win, 0, 0, 0);
    canvas_free(&v);
}

/* 空白で区切ったコマンドを実行する。なければ false */
static bool run(const char *cmd)
{
    char s[128];
    const char *argv[8];
    int n = 0;
    snprintf(s, sizeof s, "%s", cmd);
    for (char *p = strtok(s, " "); p && n < 7; p = strtok(NULL, " ")) argv[n++] = p;
    argv[n] = NULL;
    return app_run(argv);
}

static void open_setting(int i)
{
    char num[8], conf[4096];
    if (setting[i].own) {
        const char *self = getenv("SXW_SELF"), *arg = setting[i].arg, *dir = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
        if (arg) {
            const char *used = getenv("SXW_CONFIG");  /* -config で指定したもの */
            if (used && *used) snprintf(conf, sizeof conf, "%s", used);
            else if (dir && *dir == '/') snprintf(conf, sizeof conf, "%s/s-x-window/config", dir);
            else snprintf(conf, sizeof conf, "%s/.config/s-x-window/config", home ? home : "");
            arg = conf;
            make_parents(conf);
        }
        snprintf(num, sizeof num, "%d", scale);
        app_run((const char *const[]){self ? self : "/proc/self/exe", "-scale", num, "-app", setting[i].own, arg, NULL});
        return;
    }
    for (const char *const *c = setting[i].cmd; *c; c++)
        if (run(*c)) return;
    char s[256];
    snprintf(s, sizeof s, "「%s」を設定するアプリが入っていない。gnome-control-center などを入れると使える。", setting[i].name);
    app_tell(win, "コントロールパネル", s, redraw);
}

int panel_main(void)
{
    setenv("XDG_CURRENT_DESKTOP", "GNOME", 1);  /* gnome-control-center は、これがないと起動しない */
    win = app_window("panel", "コントロールパネル", PW, PH, APP_NORMAL);
    XMapWindow(dpy, win);
    for (;;) {
        XEvent e;
        if (!app_event(&e, -1)) continue;
        if (app_closed(&e)) break;
        if (e.type == Expose && !e.xexpose.count) redraw();
        if (e.type == KeyPress) {
            KeySym k = XLookupKeysym(&e.xkey, 0);
            int to = at + (k == XK_Right) - (k == XK_Left) + COLS * ((k == XK_Down) - (k == XK_Up));
            if (k == XK_Escape) break;
            if (to >= 0 && to < N) at = to;
            redraw();
            if (k == XK_Return || k == XK_KP_Enter || k == XK_space) open_setting(at);
        }
        int over = -1;
        if (e.type == MotionNotify || e.type == ButtonPress || e.type == ButtonRelease)
            for (int i = 0; i < N; i++) {
                Rect b = button_at(i);
                if (app_in(&b, e.xbutton.x, e.xbutton.y)) over = i;  /* 3 つのイベントとも、x と y は同じ場所にある */
            }
        if (e.type == MotionNotify) {
            int was = at, d = down;
            if (held < 0 && over >= 0) at = over;
            if (held >= 0) down = over == held ? held : -1;
            if (was != at || d != down) redraw();
        }
        if (e.type == ButtonPress && e.xbutton.button == Button1 && over >= 0) {
            held = down = at = over;
            redraw();
        }
        if (e.type == ButtonRelease && e.xbutton.button == Button1 && held >= 0) {
            int act = over == held ? held : -1;
            held = down = -1;
            redraw();
            if (act >= 0) open_setting(act);
        }
    }
    XCloseDisplay(dpy);
    return 0;
}
