/* 右ボタンで開くメニュー。寸法は docs/spec.md の「メニュー」による */
#include "sxw.h"
#include <X11/keysym.h>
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
    int rows, top;        /* 見えている行の数と、その先頭の項目。収まらないときは、端の行を ▲ と ▼ にして送る */
    int px, py;           /* 最後のポインターの位置 */
    bool halt;            /* 離した後、またはキーで選んだ後、ポインターを動かすまでは送らない */
    int sel, phase;
    int press_x, press_y;
    Time pressed;
    bool sticky;
    bool confirm;  /* 「終了」の終わり方のメニュー。外を押したら、すぐに閉じる */
    unsigned int button;  /* 離すのを待っているボタン */
    bool grabbed;         /* キーボードをグラブした */
    bool held;            /* 長押しで開いた */
    bool keys;            /* キーボードで開いたか、キーで選んでいる */
    bool moved;           /* 開いてからポインタを動かした。動かすまでは項目を選ばない */
    long long next_tick;
} u;

long long now_ms(void)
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
    p[m->n++] = (MenuItem){strdup(label), act, cmd ? strdup(cmd) : NULL, None};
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

/* 上から r 行目が、上へ送る ▲ なら -1、下へ送る ▼ なら 1 */
static int scroller(int r)
{
    if (r == 0 && u.top > 0) return -1;
    return r == u.rows - 1 && u.top + u.rows < u.m->n;
}

/* 項目 i が見えるように送る */
static void show_item(int i)
{
    while (i < u.top + (u.top > 0)) u.top--;
    while (i > u.top + u.rows - 1 - (u.top + u.rows < u.m->n)) u.top++;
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
    for (int n = 0; n < u.rows; n++) {
        const MenuItem *it = &u.m->item[u.top + n];
        int y = 2 + ROW * n, dir = scroller(n);
        if (dir) {
            text(&v, u.w / 2 - 6, y + 2, 12, dir < 0 ? "▲" : "▼", K);
            continue;
        }
        bool on = u.top + n == u.sel;
        if (on) fill(&v, 2, y, r - 2, y + ROW - 1, D);
        text(&v, 13, y + 2, u.w - 26, it->label, on || it->act == ACT_DISABLED ? W : K);
    }
    int s = scale;
    scale = u.s;
    blit(&v, u.win, 0, 0, 0);
    scale = s;
    canvas_free(&v);
}

/* 位置にある行。なければ -1 */
static int row_at(int rx, int ry)
{
    int x = (rx - u.x) / u.s, y = (ry - u.y) / u.s - 2;
    if (rx < u.x || ry < u.y || x < 2 || x >= u.w - 2 || y < 0 || y >= u.rows * ROW) return -1;
    return y / ROW;
}

static int item_at(int rx, int ry)
{
    int r = row_at(rx, ry);
    if (r < 0 || scroller(r)) return -1;
    Action a = u.m->item[u.top + r].act;
    return a == ACT_SEPARATOR || a == ACT_DISABLED ? -1 : u.top + r;
}

/* dir の向きに 1 行送る */
static void scroll_menu(int dir)
{
    int top = u.top + dir;
    if (top < 0 || top + u.rows > u.m->n) return;
    const int old = u.top;
    u.top = top;
    int s = item_at(u.px, u.py);
    if (s < 0 && u.keys && u.sel >= 0 &&
        (u.sel < top + (top > 0) || u.sel > top + u.rows - 1 - (top + u.rows < u.m->n))) {
        if (row_at(u.px, u.py) < 0) {
            u.top = old;  /* ポインターが外にあれば、キーで選んだ項目が見えなくなるところまでは送らない */
            return;
        }
        u.sel = -1;  /* ▲▼ を押していれば送る。見えない項目は実行しない */
    }
    if (s >= 0 || !u.keys) u.sel = s;  /* キーで選んだ項目は、ポインターが外にある間は残す */
    draw();
}

static void open_at(const Menu *m, int rx, int ry, bool center)
{
    if (u.m || m->n < 1) return;
    if (XGrabPointer(dpy, root, False, ButtonPressMask | ButtonReleaseMask | PointerMotionMask, GrabModeAsync,
                     GrabModeAsync, None, cursor_arrow, CurrentTime) != GrabSuccess)
        return;
    int tw = 108;
    for (int i = 0; i < m->n; i++)
        if (text_width(m->item[i].label) > tw) tw = text_width(m->item[i].label);
    if (tw > 360) tw = 360;
    u.w = tw + 46;
    u.rows = m->n;
    u.h = u.rows * ROW + 4;
    Rect s = monitor_at(rx, ry);
    /* モニターに収まらないときは、倍率を下げる */
    u.s = scale;
    while (u.s > 1 && (u.w * u.s > s.w || u.h * u.s > s.h)) u.s--;
    if (u.h * u.s > s.h) {
        u.rows = (s.h / u.s - 4) / ROW;
        if (u.rows < 3) u.rows = m->n < 3 ? m->n : 3;
        u.h = u.rows * ROW + 4;
    }
    u.x = rx - 4 * u.s;
    u.y = ry + 8 * u.s;
    if (center) {
        u.x = s.x + (s.w - u.w * u.s) / 2;
        u.y = s.y + (s.h - u.h * u.s) / 2;
    }
    if (u.x + u.w * u.s > s.x + s.w) u.x = s.x + s.w - u.w * u.s;
    if (u.y + u.h * u.s > s.y + s.h) u.y = s.y + s.h - u.h * u.s;
    if (u.x < s.x) u.x = s.x;
    if (u.y < s.y) u.y = s.y;
    u.m = m;
    u.phase = 0;
    u.sticky = u.held = u.keys = u.confirm = false;
    u.button = Button3;
    u.press_x = u.px = rx;
    u.press_y = u.py = ry;
    u.top = 0;
    u.halt = false;
    u.pressed = last_time;
    u.next_tick = now_ms() + TICK_MS;
    XSetWindowAttributes a = {.override_redirect = True, .background_pixmap = None, .save_under = True,
                              .event_mask = ExposureMask, .cursor = cursor_arrow};
    u.win = XCreateWindow(dpy, root, u.x, u.y, u.w * u.s, u.h * u.s, 0, CopyFromParent, InputOutput,
                          CopyFromParent, CWOverrideRedirect | CWBackPixmap | CWSaveUnder | CWEventMask | CWCursor, &a);
    XMapRaised(dpy, u.win);
    volume_raise();  /* 音量の表示は、メニューよりも前に出す */
    u.sel = -1;  /* 画面の端では、押した位置に項目が重なることがある */
    u.moved = false;
    /* 失敗しても、ポインターで開いたときはポインターだけで操作できる */
    u.grabbed = XGrabKeyboard(dpy, root, False, GrabModeAsync, GrabModeAsync, CurrentTime) == GrabSuccess;
    draw();
}

void menu_open(const Menu *m, int rx, int ry)
{
    open_at(m, rx, ry, false);
}

static bool selectable(int i)
{
    return u.m->item[i].act != ACT_SEPARATOR && u.m->item[i].act != ACT_DISABLED;
}

/* sel から dir の向きに、最初の選べる項目を選ぶ */
static void select_from(int sel, int dir)
{
    int n = u.m->n;
    for (int i = 0; i < n; i++) {
        int k = ((sel + dir * i) % n + n) % n;
        if (!selectable(k)) continue;
        u.sel = k;
        show_item(k);
        break;
    }
    draw();
}

/* キーボードで開く。center が偽なら左端のアイコンの右に、真なら画面の中央に出す */
bool menu_open_keys(const Menu *m, bool center, int sel)
{
    Rect s = monitor_at(active ? active->x + active->w / 2 : 0, active ? active->y + active->h / 2 : 0);
    if (!center) s = monitor_at(0, 0);
    open_at(m, desktop_launcher_right(s) + 4 * scale, s.y, center);
    if (u.m != m) return false;
    if (!u.grabbed) {
        menu_close();
        return false;
    }
    u.sticky = u.keys = true;
    u.button = 0;
    select_from(sel, 1);
    return true;
}

/* menu_open_keys と同じ位置に開く。キーボードをグラブできなくても、ポインターで選べるように開いたままにする */
void menu_open_system(const Menu *m)
{
    if (!menu_open_keys(m, false, 0)) {
        Rect s = monitor_at(0, 0);
        open_at(m, desktop_launcher_right(s) + 4 * scale, s.y, false);
        if (u.m != m) return;
        u.sticky = true;
        u.button = 0;
    }
    /* 「終了」の続けて押した 2 回目で項目を選ばないように、押した位置はポインターの位置にする。
       メニューの原点のままだと、すぐに動かしたとみなされて、2 回目の押下で項目が決まる */
    Window r, w;
    int x, y, wx, wy;
    unsigned int mask;
    if (XQueryPointer(dpy, root, &r, &w, &x, &y, &wx, &wy, &mask)) {
        u.press_x = u.px = x;
        u.press_y = u.py = y;
    }
    u.confirm = u.m == m;
}

/* 左ボタンの長押しで開いた。動かさずに離したら、開いたままにする */
void menu_hold(void)
{
    u.button = Button1;
    u.held = true;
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
    XUngrabKeyboard(dpy, CurrentTime);
    u.win = None;
    u.m = NULL;
}

void menu_passed(int rx, int ry)
{
    if (abs(rx - u.press_x) > SLOP * scale || abs(ry - u.press_y) > SLOP * scale) u.moved = true;
}

void menu_motion(int rx, int ry)
{
    if (rx != u.px || ry != u.py) u.halt = false;
    u.px = rx;
    u.py = ry;
    menu_passed(rx, ry);
    int s = u.moved ? item_at(rx, ry) : -1;
    if (s < 0 && u.keys) return;  /* キーで選んだ項目を、ポインターが外にある間は残す */
    if (s == u.sel) return;
    u.sel = s;
    draw();
}

/* 開いたままのメニューで、もう一度押した。続けて押した 2 回目なら、動かさない限り項目を選ばない */
void menu_press(unsigned int button, int rx, int ry)
{
    if (button == Button4 || button == Button5) {
        u.px = rx;
        u.py = ry;
        scroll_menu(button == Button4 ? -1 : 1);
        return;
    }
    /* 終わり方のメニューでは、外を押したら取り消す。開いてすぐ (「終了」を続けて押した 2 回目) で動かして
       いなければ、メニューの中でも外でも閉じずに無視する。どちらも、押したまま項目まで動かして離しても選ばない (電源を切らない) */
    if (u.confirm && !u.moved && (uint32_t)(last_time - u.pressed) <= 500)
        return;  /* メニューの中でも外でも。u.button を記録しないので、離しても選ばない */
    if (u.confirm && (rx < u.x || ry < u.y || rx >= u.x + u.w * u.s || ry >= u.y + u.h * u.s)) {
        menu_close();
        return;
    }
    if (u.sticky && !u.button) u.button = button;  /* 最初に押したボタンを離したときだけ選ぶ */
    if (u.sticky && (uint32_t)(last_time - u.pressed) > 500) u.moved = true;
    menu_motion(rx, ry);
    u.halt = false;
}

/* ボタンを離した。選ばれた項目があれば返す */
const MenuItem *menu_release(unsigned int button, int rx, int ry)
{
    if (button != u.button) return NULL;  /* 押したまま選ぶときは、開いたボタンを離すまで待つ */
    menu_motion(rx, ry);
    if (!u.sticky && !u.moved && (u.held || (uint32_t)(last_time - u.pressed) < STICKY_MS)) {
        u.sticky = true;
        u.button = 0;
        return NULL;
    }
    int r = row_at(rx, ry);
    if (r >= 0 && scroller(r)) {  /* ▲ か ▼ の上で離しても閉じない */
        u.sticky = u.halt = true;
        u.button = 0;
        return NULL;
    }
    const MenuItem *it = u.sel >= 0 && u.sel == item_at(rx, ry) ? &u.m->item[u.sel] : NULL;
    menu_close();
    return it;
}

/* キーが押された。項目が決まれば返して、メニューを閉じる */
const MenuItem *menu_key(KeySym k)
{
    if (!u.m) return NULL;
    const MenuItem *it = NULL;
    switch (k) {
    case XK_Down: case XK_KP_Down: u.keys = u.halt = true; select_from(u.sel + 1, 1); return NULL;
    case XK_Up: case XK_KP_Up: u.keys = u.halt = true; select_from(u.sel < 0 ? -1 : u.sel - 1, -1); return NULL;
    case XK_Return: case XK_KP_Enter: case XK_space:
        if (u.sel >= 0) it = &u.m->item[u.sel];
        break;
    case XK_Escape: break;
    default: return NULL;
    }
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
    int r = u.moved && !u.halt ? row_at(u.px, u.py) : -1;
    if (r >= 0 && scroller(r)) scroll_menu(scroller(r));
    draw();
}
