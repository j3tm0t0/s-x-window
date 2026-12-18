/* 右ボタンで開くメニュー。寸法は docs/spec.md の「メニュー」による */
#include "sxw.h"
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define ROW 16
#define TICK_MS 100       /* 外周の破線を 1 ドット進める間隔 */
#define STICKY_MS 300     /* これより短いクリックなら、離してもメニューを開いたままにする */

static struct {
    Window win;
    const Menu *m;
    int x, y, w, h;       /* 位置は画素、大きさは論理ドット */
    int s;                /* 倍率 */
    int sel, phase;
    int press_x, press_y;
    Time pressed;
    bool sticky;
    unsigned int button;  /* 離すのを待っているボタン */
    bool moved;           /* 開いてからポインタを動かした。動かすまでは項目を選ばない */
    long long next_tick;
} u;

static long long now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

void menu_add(Menu *m, const char *label, Action act, const char *cmd)
{
    MenuItem *p = realloc(m->item, (m->n + 1) * sizeof *p);
    if (!p) return;
    m->item = p;
    p[m->n++] = (MenuItem){strdup(label), act, cmd ? strdup(cmd) : NULL};
}

void menu_clear(Menu *m)
{
    for (int i = 0; i < m->n; i++) {
        free(m->item[i].label);
        free(m->item[i].cmd);
    }
    free(m->item);
    *m = (Menu){NULL, 0};
}

bool menu_active(void)
{
    return u.m != NULL;
}

static void draw(void)
{
    Canvas v = canvas_new(u.w, u.h, L);
    int r = u.w - 1, b = u.h - 1;
    fill(&v, 1, 1, r - 1, 1, W);
    fill(&v, 1, 1, 1, b - 1, W);
    fill(&v, 1, b - 1, r - 1, b - 1, K);
    fill(&v, r - 1, 1, r - 1, b - 1, K);
    /* 外周の破線。角をまたいで 1 周つながる */
    int total = 2 * (r + b);
    for (int i = 0; i < total; i++) {
        int x, y;
        if (i < r) x = i, y = 0;
        else if (i < r + b) x = r, y = i - r;
        else if (i < 2 * r + b) x = r - (i - r - b), y = b;
        else x = 0, y = b - (i - 2 * r - b);
        dot(&v, x, y, (i + 8 - u.phase) / 4 % 2 ? W : K);
    }
    for (int i = 0; i < u.m->n; i++) {
        const MenuItem *it = &u.m->item[i];
        int y = 2 + ROW * i;
        bool on = i == u.sel;
        if (on) fill(&v, 2, y, r - 2, y + ROW - 1, D);
        text(&v, 13, y + 2, u.w - 26, it->label, on || it->act == ACT_DISABLED ? W : K);
    }
    int s = scale;
    scale = u.s;
    blit(&v, u.win, 0, 0, 0);
    scale = s;
    canvas_free(&v);
}

static int item_at(int rx, int ry)
{
    int x = (rx - u.x) / u.s, y = (ry - u.y) / u.s - 2;
    if (rx < u.x || ry < u.y || x < 2 || x >= u.w - 2 || y < 0 || y >= u.m->n * ROW) return -1;
    Action a = u.m->item[y / ROW].act;
    return a == ACT_SEPARATOR || a == ACT_DISABLED ? -1 : y / ROW;
}

void menu_open(const Menu *m, int rx, int ry)
{
    if (u.m || m->n < 1) return;
    if (XGrabPointer(dpy, root, False, ButtonPressMask | ButtonReleaseMask | PointerMotionMask, GrabModeAsync,
                     GrabModeAsync, None, cursor_arrow, CurrentTime) != GrabSuccess)
        return;
    int tw = 108;
    for (int i = 0; i < m->n; i++)
        if (text_width(m->item[i].label) > tw) tw = text_width(m->item[i].label);
    u.w = tw + 46;
    u.h = m->n * ROW + 4;
    Rect s = monitor_at(rx, ry);
    /* モニターに収まらないときは、倍率を下げる */
    u.s = scale;
    while (u.s > 1 && (u.w * u.s > s.w || u.h * u.s > s.h)) u.s--;
    u.x = rx - 4 * u.s;
    u.y = ry + 8 * u.s;
    if (u.x + u.w * u.s > s.x + s.w) u.x = s.x + s.w - u.w * u.s;
    if (u.y + u.h * u.s > s.y + s.h) u.y = s.y + s.h - u.h * u.s;
    if (u.x < s.x) u.x = s.x;
    if (u.y < s.y) u.y = s.y;
    u.m = m;
    u.phase = 0;
    u.sticky = false;
    u.button = Button3;
    u.press_x = rx;
    u.press_y = ry;
    u.pressed = last_time;
    u.next_tick = now_ms() + TICK_MS;
    XSetWindowAttributes a = {.override_redirect = True, .background_pixmap = None, .save_under = True,
                              .event_mask = ExposureMask, .cursor = cursor_arrow};
    u.win = XCreateWindow(dpy, root, u.x, u.y, u.w * u.s, u.h * u.s, 0, CopyFromParent, InputOutput,
                          CopyFromParent, CWOverrideRedirect | CWBackPixmap | CWSaveUnder | CWEventMask | CWCursor, &a);
    XMapRaised(dpy, u.win);
    u.sel = -1;  /* 画面の端では、押した位置に項目が重なることがある */
    u.moved = false;
    draw();
}

/* ウィンドウの重なり順を変えた後も、メニューを一番前に置く */
void menu_raise(void)
{
    if (u.m) XRaiseWindow(dpy, u.win);
}

void menu_close(void)
{
    if (!u.m) return;
    XDestroyWindow(dpy, u.win);
    XUngrabPointer(dpy, CurrentTime);
    u.win = None;
    u.m = NULL;
}

void menu_motion(int rx, int ry)
{
    if (abs(rx - u.press_x) > 3 * u.s || abs(ry - u.press_y) > 3 * u.s) u.moved = true;
    int s = u.moved ? item_at(rx, ry) : -1;
    if (s == u.sel) return;
    u.sel = s;
    draw();
}

/* 開いたままのメニューで、もう一度押した。続けて押した 2 回目なら、動かさない限り項目を選ばない */
void menu_press(unsigned int button, int rx, int ry)
{
    if (u.sticky && !u.button) u.button = button;  /* 最初に押したボタンを離したときだけ選ぶ */
    if (u.sticky && (uint32_t)(last_time - u.pressed) > 500) u.moved = true;
    menu_motion(rx, ry);
}

/* ボタンを離した。選ばれた項目があれば返す */
const MenuItem *menu_release(unsigned int button, int rx, int ry)
{
    if (button != u.button) return NULL;  /* 押したまま選ぶときは、開いたボタンを離すまで待つ */
    menu_motion(rx, ry);
    if (!u.sticky && !u.moved && (uint32_t)(last_time - u.pressed) < STICKY_MS) {
        u.sticky = true;
        u.button = 0;
        return NULL;
    }
    const MenuItem *it = u.sel >= 0 ? &u.m->item[u.sel] : NULL;
    menu_close();
    return it;
}

void menu_expose(Window w)
{
    if (u.m && w == u.win) draw();
}

/* 次に menu_tick を呼ぶまでのミリ秒。メニューが開いていなければ -1 */
int menu_timeout(void)
{
    if (!u.m) return -1;
    long long t = u.next_tick - now_ms();
    return t > 0 ? (int)t : 0;
}

void menu_tick(void)
{
    if (!u.m || now_ms() < u.next_tick) return;
    u.next_tick = now_ms() + TICK_MS;
    u.phase = (u.phase + 1) % 8;
    draw();
}
