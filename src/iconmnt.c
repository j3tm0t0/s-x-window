/* アイコンメンテ。拡張子ごとに、ファイル窓で使う絵と開くコマンドを決める */
#define _GNU_SOURCE
#include "sxw.h"
#include <X11/keysym.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ZOOM 6
#define GX 12
#define GY 60
#define IW 388
#define IH 272

static const Rect name_box = {88, 8, 90, 18}, command_box = {88, 32, 288, 18},
                  dots = {GX, GY, ICON_W * ZOOM, ICON_H * ZOOM}, step[] = {{186, 8, 18, 18}, {206, 8, 18, 18}};
static const struct { Rect r; const char *label; } button[] = {
    {{298, 166, 80, 18}, "書類の絵"}, {{298, 188, 80, 18}, "消去"}, {{298, 210, 80, 18}, "1 つ戻す"},
    {{12, 248, 58, 18}, "登録"}, {{78, 248, 58, 18}, "削除"}, {{320, 248, 58, 18}, "閉じる"},
};
enum { PAPER, WIPE, BACK, SAVE, REMOVE, CLOSE, NBUTTONS };
static const enum color palette[] = {K, D, L, W, G};

static Window win;
static Field name, command;
static Type now, before;       /* before: 最後に描き始める前の絵 */
static int focus, color, down = -1, held = -1, down_step = -1;
static bool dirty;
static char note[128];

static Rect swatch(int i) { return (Rect){298 + 27 * (i % 3), GY + 27 * (i / 3), 24, 24}; }

static void paper(Type *t)
{
    Canvas v = canvas_new(ICON_W, ICON_H, L);
    draw_paper(&v, 0, 0);
    for (int y = 0; y < ICON_H; y++)
        for (int x = 0; x < ICON_W; x++) t->dot[y][x] = v.p[y * ICON_W + x];
    canvas_free(&v);
    t->drawn = true;
}

static void redraw(void)
{
    Canvas v = canvas_new(IW, IH, L);
    app_text(&v, 12, 11, "拡張子");
    field_draw(&v, &name_box, &name, focus == 0);
    for (int i = 0; i < 2; i++) {
        app_button(&v, &step[i], "", down_step == i);
        for (int k = 0; k < 5; k++) {
            int x = step[i].x + (i ? 11 - k : 6 + k);
            fill(&v, x, step[i].y + 8 - k, x, step[i].y + 8 + k, down_step == i ? K : W);
        }
    }
    app_text(&v, 12, 35, "コマンド");
    field_draw(&v, &command_box, &command, focus == 1);
    fill(&v, GX - 2, GY - 2, GX + dots.w, GY + dots.h, W);
    fill(&v, GX - 2, GY - 2, GX + dots.w - 1, GY + dots.h - 1, D);
    for (int y = 0; y < ICON_H; y++)
        for (int x = 0; x < ICON_W; x++)
            fill(&v, GX + x * ZOOM, GY + y * ZOOM, GX + x * ZOOM + ZOOM - 1, GY + y * ZOOM + ZOOM - 1, now.dot[y][x]);
    for (int i = 0; i < 5; i++) {
        Rect r = swatch(i);
        fill(&v, r.x, r.y, r.x + r.w - 1, r.y + r.h - 1, i == color ? K : D);
        fill(&v, r.x + 1, r.y + 1, r.x + r.w - 2, r.y + r.h - 2, i == color ? W : L);
        fill(&v, r.x + 3, r.y + 3, r.x + r.w - 4, r.y + r.h - 4, palette[i]);
    }
    app_groove(&v, 298, 118, 377, 158);
    for (int y = 0; y < ICON_H; y++)
        for (int x = 0; x < ICON_W; x++) dot(&v, 316 + x, 123 + y, now.dot[y][x]);
    for (int i = 0; i < NBUTTONS; i++) app_button(&v, &button[i].r, button[i].label, i == down);
    text(&v, 146, 251, 170, note, K);
    blit(&v, win, 0, 0, 0);
    canvas_free(&v);
}

static bool may_leave(void)
{
    return !dirty || !app_ask(win, "アイコンメンテ", "変えたところを登録していない。捨てるか。", NULL,
                              (const char *const[]){"捨てる", "取消", NULL}, redraw);
}

/* 拡張子を替えて、登録してあるものを読む */
static void show(const char *ext)
{
    if (!type_load(ext, &now)) {
        now = (Type){0};
        snprintf(note, sizeof note, "%s", *ext ? "まだ登録していない" : "");
    } else snprintf(note, sizeof note, "登録済み");
    if (!now.drawn) paper(&now);
    before = now;
    field_set(&name, ext);
    field_set(&command, now.command);
    dirty = false;
}

static void save(void)
{
    char ext[TYPE_NAME];
    if (!type_name(ext, name.s)) {
        app_tell(win, "アイコンメンテ", "拡張子は、15 文字までの英数字で書く。", redraw);
        return;
    }
    if (strlen(command.s) >= sizeof now.command) {
        app_tell(win, "アイコンメンテ", "コマンドが長すぎる。", redraw);
        return;
    }
    strcpy(now.command, command.s);
    if (!type_save(ext, &now)) {
        app_tell(win, "アイコンメンテ", strerror(errno), redraw);
        return;
    }
    field_set(&name, ext);
    dirty = false;
    snprintf(note, sizeof note, "登録した");
}

static void act(int i)
{
    char ask[256];
    switch (i) {
    case PAPER: before = now; paper(&now); dirty = true; break;
    case WIPE:
        before = now;
        for (int y = 0; y < ICON_H; y++)
            for (int x = 0; x < ICON_W; x++) now.dot[y][x] = L;
        dirty = true;
        break;
    case BACK: {
        Type t = now;
        now = before;
        before = t;
        if (memcmp(now.dot, t.dot, sizeof t.dot)) dirty = true;
        break;
    }
    case SAVE: save(); break;
    case REMOVE:
        if (!type_load(name.s, &(Type){0})) {
            snprintf(note, sizeof note, "登録していない");
            break;
        }
        snprintf(ask, sizeof ask, "「%.40s」の登録を削除する。%s", name.s, dirty ? "登録していない、変えたところも捨てる。" : "");
        if (app_ask(win, "アイコンメンテ", ask, NULL, (const char *const[]){"削除", "取消", NULL}, redraw)) break;
        if (!type_remove(name.s)) snprintf(note, sizeof note, "削除できない");
        else {
            char ext[sizeof name.s];
            strcpy(ext, name.s);
            show(ext);
            snprintf(note, sizeof note, "削除した");
        }
        break;
    }
}

/* 前の位置から px、py まで線を引く。from なら、そこに点を打つ */
static void paint(int px, int py, int c, bool from)
{
    static int x0, y0;
    int x = px / scale - GX, y = py / scale - GY;
    x = px < 0 || x < 0 ? 0 : x >= dots.w ? ICON_W - 1 : x / ZOOM;
    y = py < 0 || y < 0 ? 0 : y >= dots.h ? ICON_H - 1 : y / ZOOM;
    if (from) x0 = x, y0 = y;
    int n = abs(x - x0) > abs(y - y0) ? abs(x - x0) : abs(y - y0);
    for (int i = 0; i <= n; i++) now.dot[y0 + (n ? (y - y0) * i / n : 0)][x0 + (n ? (x - x0) * i / n : 0)] = palette[c];
    x0 = x;
    y0 = y;
    dirty = true;
}

int iconmnt_main(const char *ext)
{
    win = app_window("iconmnt", "アイコンメンテ", IW, IH, APP_NORMAL);
    char first[TYPE_NAME] = "";
    if (ext) type_name(first, ext);
    show(first);
    XMapWindow(dpy, win);
    app_input(win);
    int drawing = -1;
    for (;;) {
        XEvent e;
        if (!app_event(&e, -1) || app_clipboard(&e)) continue;
        if (app_closed(&e) && may_leave()) break;
        if (e.type == Expose && !e.xexpose.count) redraw();
        if (e.type == KeyPress) {
            KeySym k = XLookupKeysym(&e.xkey, 0);
            Field *f = focus ? &command : &name;
            char was[sizeof f->s];
            strcpy(was, f->s);
            if (k == XK_Escape && may_leave()) break;
            if (k == XK_Tab) focus = !focus;
            else if (k == XK_Return || k == XK_KP_Enter) {
                if (focus) save();
                else if (may_leave()) {
                    show(was);
                    focus = 1;
                }
            } else if (field_key(f, win, &e) && focus && strcmp(was, f->s)) dirty = true;
            redraw();
        }
        if (e.type == ButtonPress && (e.xbutton.button == Button1 || e.xbutton.button == Button3)) {
            int x = e.xbutton.x, y = e.xbutton.y;
            if (app_in(&dots, x, y) && drawing < 0) {
                before = now;
                drawing = e.xbutton.button == Button1 ? color : 2;  /* 右ボタンは地の色 */
                paint(x, y, drawing, true);
            }
            if (e.xbutton.button == Button1) {
                for (int i = 0; i < 5; i++) {
                    Rect r = swatch(i);
                    if (app_in(&r, x, y)) color = i;
                }
                for (int i = 0; i < NBUTTONS; i++)
                    if (app_in(&button[i].r, x, y)) held = down = i;
                for (int i = 0; i < 2; i++)
                    if (app_in(&step[i], x, y)) down_step = i;
                if (app_in(&name_box, x, y)) field_press(&name, &name_box, x), focus = 0;
                if (app_in(&command_box, x, y)) field_press(&command, &command_box, x), focus = 1;
            }
            redraw();
        }
        if (e.type == MotionNotify) {
            if (drawing >= 0) paint(e.xmotion.x, e.xmotion.y, drawing, false);
            if (held >= 0) down = app_in(&button[held].r, e.xmotion.x, e.xmotion.y) ? held : -1;
            if ((drawing >= 0 || held >= 0) && !XPending(dpy)) redraw();
        }
        if (e.type == ButtonRelease && (e.xbutton.button == Button1 || e.xbutton.button == Button3)) {
            int i = held >= 0 && app_in(&button[held].r, e.xbutton.x, e.xbutton.y) ? held : -1;
            int s = down_step >= 0 && app_in(&step[down_step], e.xbutton.x, e.xbutton.y) ? down_step : -1;
            drawing = held = down = down_step = -1;
            redraw();
            char to[TYPE_NAME];
            if (s >= 0 && may_leave()) {
                if (type_step(name.s, s ? 1 : -1, to)) show(to);
                else snprintf(note, sizeof note, "登録したものがない");
            }
            if (i == CLOSE && may_leave()) break;
            act(i);
            redraw();
        }
    }
    XCloseDisplay(dpy);
    return 0;
}
