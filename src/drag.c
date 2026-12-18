/* タイトルバーとサイズ変更ボタンのドラッグ。動かしている間は破線の枠だけを表示する */
#include "sxw.h"
#include <X11/extensions/shape.h>
#include <stdlib.h>

#define DASH 4  /* 破線の 1 区切りの長さ (論理ドット) */

#define MIN_FRAME_W 64  /* サイズを変えるときの枠の最小の幅 (論理ドット) */

static struct {
    Client *c;
    Part part;
    int rx, ry;       /* 押した位置 */
    int px, py;       /* 最後のポインタの位置 */
    Rect r;           /* 枠全体 */
    Rect from;        /* 押したときの位置と、中身の大きさ。途中でアプリが変えても、ポインタが動いた分だけ動かす */
    int want_w, want_h;  /* 制約を当てはめる前の大きさ */
    bool moved;
    Window outline;
} d;

bool drag_active(void)
{
    return d.c != NULL;
}

static int hline(XRectangle *r, int n, int y, int w)
{
    for (int x = 0; x < w; x += 2 * DASH * scale) {
        int l = DASH * scale;
        r[n++] = (XRectangle){x, y, x + l > w ? w - x : l, scale};
    }
    return n;
}

static int vline(XRectangle *r, int n, int x, int h)
{
    for (int y = 0; y < h; y += 2 * DASH * scale) {
        int l = DASH * scale;
        r[n++] = (XRectangle){x, y, scale, y + l > h ? h - y : l};
    }
    return n;
}

static void show_outline(bool reshape)
{
    if (!d.outline) {
        XSetWindowAttributes a = {.override_redirect = True, .background_pixel = pixel[K]};
        d.outline = XCreateWindow(dpy, root, d.r.x, d.r.y, d.r.w, d.r.h, 0, CopyFromParent, InputOutput,
                                  CopyFromParent, CWOverrideRedirect | CWBackPixel, &a);
        reshape = true;
    }
    XMoveResizeWindow(dpy, d.outline, d.r.x, d.r.y, d.r.w, d.r.h);
    if (reshape) {
        int step = 2 * DASH * scale;
        XRectangle *r = malloc((3 * (d.r.w / step + 1) + 2 * (d.r.h / step + 1)) * sizeof *r);
        if (!r) return;
        int n = hline(r, 0, 0, d.r.w);
        n = hline(r, n, d.r.h - scale, d.r.w);
        if (d.c->type != FRAME_NONE) n = hline(r, n, frame_extents(d.c).t, d.r.w);
        n = vline(r, n, 0, d.r.h);
        n = vline(r, n, d.r.w - scale, d.r.h);
        XShapeCombineRectangles(dpy, d.outline, ShapeBounding, 0, 0, r, n, ShapeSet, Unsorted);
        free(r);
    }
    XMapRaised(dpy, d.outline);
}

void drag_start(Client *c, Part part, int rx, int ry)
{
    /* 枠を押したときのグラブが、ボタンを離すまで続く。ここで別にグラブすると、すぐ後のクリックがアプリに届かなくなる */
    Extents e = frame_extents(c);
    d.c = c;
    d.part = part;
    d.rx = rx;
    d.ry = ry;
    d.r = (Rect){c->x, c->y, e.l + c->w + e.r, e.t + c->h + e.b};
    d.from = (Rect){c->x, c->y, c->w, c->h};
    d.moved = false;
    if (part == PART_CLOSE) {
        c->close_down = true;
        frame_draw(c);
    }
}

void drag_motion(int rx, int ry)
{
    Client *c = d.c;
    if (!c) return;
    d.px = rx;
    d.py = ry;
    Extents e = frame_extents(c);
    if (d.part == PART_CLOSE) {
        bool in = frame_part(c, rx - c->x, ry - c->y) == PART_CLOSE;
        if (in != c->close_down) {
            c->close_down = in;
            frame_draw(c);
        }
        return;
    }
    if (!d.moved && abs(rx - d.rx) <= scale && abs(ry - d.ry) <= scale) return;
    d.moved = true;
    if (d.part == PART_TITLE) {
        bool reshape = d.r.w != e.l + c->w + e.r || d.r.h != e.t + c->h + e.b;
        d.r.w = e.l + c->w + e.r;
        d.r.h = e.t + c->h + e.b;
        int x = d.from.x + rx - d.rx, y = d.from.y + ry - d.ry;
        /* タイトルバーが画面の外に出て、つかめなくならないようにする */
        int sw = DisplayWidth(dpy, screen), sh = DisplayHeight(dpy, screen), keep = 16 * scale;
        if (x > sw - keep) x = sw - keep;
        if (x < keep - d.r.w) x = keep - d.r.w;
        if (y > sh - keep) y = sh - keep;
        if (y < 0) y = 0;
        desktop_clear_launcher(d.r.w, &x, y);
        d.r.x = x;
        d.r.y = y;
        show_outline(reshape);
    } else {
        int w = d.from.w + rx - d.rx, h = d.from.h + ry - d.ry;
        d.want_w = w;
        d.want_h = h;
        client_constrain(c, c->type == FRAME_NORMAL ? MIN_FRAME_W * scale - e.l - e.r : 0, &w, &h);
        d.r = (Rect){c->x, c->y, e.l + w + e.r, e.t + h + e.b};
        show_outline(true);
    }
}

static Client *finish(void)
{
    Client *c = d.c;
    if (d.outline) XDestroyWindow(dpy, d.outline);
    d.outline = None;
    d.c = NULL;
    return c;
}

/* ダブルクリックの判定用。最後にサイズ変更ボタンをクリックしたウィンドウと時刻 */
static const Client *last;
static Time last_click;

void drag_end(int rx, int ry)
{
    if (!d.c) return;
    drag_motion(rx, ry);
    Client *c = finish();
    Extents e = frame_extents(c);
    if (d.part != PART_SIZE) last = NULL;
    if (d.part == PART_CLOSE) {
        bool close = c->close_down;
        c->close_down = false;
        frame_draw(c);
        if (close) client_close(c);
        return;
    }
    if (d.moved) {
        /* ドラッグの間に、アプリが大きさやヒントを変えていることがある */
        int w = c->w, h = c->h;
        if (d.part == PART_SIZE) {
            w = d.want_w;  /* 制約を 2 回当てはめると、丸めで破線とずれる */
            h = d.want_h;
            client_constrain(c, c->type == FRAME_NORMAL ? MIN_FRAME_W * scale - e.l - e.r : 0, &w, &h);
        }
        if (w != c->w || h != c->h) c->maximized = false;  /* 動かしただけなら、元の大きさに戻せるようにしておく */
        client_place(c, d.r.x, d.r.y, w, h);
        client_keep_reachable(c);  /* モニターのすき間に置かれたとき */
        last = NULL;
    } else if (d.part == PART_SIZE) {
        if (last == c && (uint32_t)(last_time - last_click) < 500) {
            last = NULL;
            client_toggle_maximize(c);
        } else {
            last = c;
            last_click = last_time;
        }
    }
}

void drag_cancel(void)
{
    if (!d.c) return;
    Client *c = finish();
    last = NULL;
    c->close_down = false;
    frame_draw(c);
}

/* 操作している間に、アプリの都合で位置か大きさが変わった。破線を合わせる */
void drag_refresh(Client *c)
{
    if (d.c == c && d.moved) drag_motion(d.px, d.py);
}

/* 操作しているウィンドウがモーダルなウィンドウに遮られたら、取り消す。クローズボタンは、アクティブでなくなると消えるので、
   そのときも取り消す */
void drag_check(void)
{
    if (d.c && d.c != active && (d.part == PART_CLOSE || client_blocked(d.c))) drag_cancel();
}

/* サイズ変更ボタン以外を押した。前後のクリックをダブルクリックとみなさない */
void drag_forget_click(void)
{
    last = NULL;
}

void drag_client_gone(const Client *c)
{
    if (d.c == c) drag_cancel();
    if (last == c) last = NULL;
}
