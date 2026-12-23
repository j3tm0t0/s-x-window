/* 時計。枠のないウィンドウに自分で枠を描く。寸法は docs/spec.md の「時計」による */
#include "sxw.h"
#include <X11/keysym.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define CW 124
#define CH 21

static const Rect knob = {3, 5, 11, 11}, mark = {108, 5, 11, 11};

static void now(char *s, size_t n, bool date)
{
    static const char *const day[] = {"日", "月", "火", "水", "木", "金", "土"};
    time_t t = time(NULL);
    struct tm tm;
    if (!localtime_r(&t, &tm)) tm = (struct tm){.tm_mday = 1};
    if (date)
        snprintf(s, n, "%02d/%02d/%02d(%s)", tm.tm_year % 100, tm.tm_mon + 1, tm.tm_mday, day[tm.tm_wday]);
    else snprintf(s, n, "%s  %02d:%02d", tm.tm_hour < 12 ? "AM" : "PM", tm.tm_hour % 12, tm.tm_min);
}

static void draw_knob(Canvas *v, bool down)
{
    /* 半径 4 の円。光は左上から当たり、影が右下に 1 ドットずれる。押すと明暗が逆になる */
    for (int k = 1; k >= 0; k--)
        for (int y = -4; y <= 4; y++)
            for (int x = -4; x <= 4; x++) {
                int r = x * x + y * y, t = down ? -(x + y) : x + y;
                if (r <= 18) dot(v, 8 + x + k, 10 + y + k, k || r > 10 ? K : t < 1 ? W : t < 3 ? L : D);
            }
}

static void draw_mark(Canvas *v, bool down)
{
    fill(v, 109, 6, 117, 14, down ? W : K);
    fill(v, 109, 6, 116, 13, down ? K : W);
    fill(v, 110, 7, 116, 13, down ? D : L);
    for (int i = 0; i < 5; i++) {
        dot(v, 111 + i, 8 + i, down ? L : K);
        dot(v, 115 - i, 8 + i, down ? L : K);
    }
}

static void draw(Window w, const char *s, const Rect *held)
{
    Canvas v = canvas_new(CW, CH, K);
    fill(&v, 0, 0, 120, 18, D);
    fill(&v, 0, 0, 120, 0, W);
    fill(&v, 0, 0, 0, 18, W);
    fill(&v, 1, 1, 1, 18, L);
    fill(&v, 15, 2, 103, 16, K);
    fill(&v, 16, 3, 103, 17, W);
    fill(&v, 16, 3, 102, 16, D);
    fill(&v, 17, 4, 101, 15, W);
    fill(&v, 104, 2, 104, 17, L);
    int tw = text_width(s);
    text(&v, 17 + (93 - tw) / 2, 5, tw, s, K);  /* 真ん中より 4 ドット右 */
    draw_knob(&v, held == &knob);
    draw_mark(&v, held == &mark);
    blit(&v, w, 0, 0, 0);
    canvas_free(&v);
}

int clock_main(void)
{
    Window w = app_window("clock", "時計", CW, CH, APP_BARE);
    static const Rect shape[] = {{0, 0, 122, 2}, {0, 2, CW, 18}, {4, 20, CW - 4, 1}};
    app_shape(w, shape, 3);
    XMapWindow(dpy, w);
    bool date = false;
    const Rect *held = NULL, *shown_held = NULL;  /* 押しているボタンと、押した表示になっているボタン */
    char s[64], shown[64] = "";
    for (;;) {
        XEvent e;
        bool redraw = false;
        if (app_event(&e, 1000)) {
            if (app_closed(&e)) break;
            if (e.type == Expose && !e.xexpose.count) redraw = true;
            if (e.type == KeyPress && XLookupKeysym(&e.xkey, 0) == XK_space) date = !date;
            if (e.type == ButtonPress && e.xbutton.button == Button1) {
                held = app_in(&knob, e.xbutton.x, e.xbutton.y) ? &knob
                       : app_in(&mark, e.xbutton.x, e.xbutton.y) ? &mark : NULL;
                shown_held = held;
                redraw = true;
                if (!held) app_move(&e.xbutton);
            }
            if (e.type == MotionNotify && held) {
                const Rect *h = app_in(held, e.xmotion.x, e.xmotion.y) ? held : NULL;
                if (h != shown_held) redraw = true;
                shown_held = h;
            }
            if (e.type == ButtonRelease && e.xbutton.button == Button1 && held) {
                bool in = app_in(held, e.xbutton.x, e.xbutton.y);
                if (in && held == &mark) break;
                if (in) date = !date;
                held = shown_held = NULL;
                redraw = true;
            }
        }
        now(s, sizeof s, date);
        if (!redraw && !strcmp(s, shown)) continue;
        draw(w, s, shown_held);
        strcpy(shown, s);
    }
    XCloseDisplay(dpy);
    return 0;
}
