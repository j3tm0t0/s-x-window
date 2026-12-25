/* タイトルバーとサイズ変更ボタンのドラッグ。動かしている間は破線の枠だけを表示する */
#include "sxw.h"
#include <X11/extensions/shape.h>
#include <X11/keysym.h>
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
    int sx, sy;       /* 動かす辺。-1 は左か上、1 は右か下、0 は動かさない */
    bool moved;
    Fill snap;        /* 画面の端まで動かしたので、離したら広げる */
    Rect home;        /* その画面 */
    unsigned int button;  /* 離したら終わるボタン */
    bool grab;        /* ポインタをグラブした */
    bool keys;        /* キーボードで動かしている */
    int kx, ky;       /* キーで動かした量 */
    Window outline;
} d;

/* 押しただけで、まだ動かしていない */
bool drag_still(void)
{
    return d.c && !d.moved && !d.keys && (d.part == PART_TITLE);
}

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
    volume_raise();  /* 音量の表示は、輪郭よりも前に出す */
}

static bool begin(Client *c, Part part, int rx, int ry, int sx, int sy, bool grab)
{
    /* 枠を押したときは、そのときのグラブがボタンを離すまで続く。別にグラブすると、すぐ後のクリックがアプリに届かなくなる */
    d.grab = grab;
    if (grab && XGrabPointer(dpy, root, True, ButtonPressMask | ButtonReleaseMask | ButtonMotionMask, GrabModeAsync,
                             GrabModeAsync, None, cursor_arrow, CurrentTime) != GrabSuccess)
        return false;
    Extents e = frame_extents(c);
    d.c = c;
    d.part = part;
    d.rx = rx;
    d.ry = ry;
    d.sx = sx;
    d.sy = sy;
    d.r = (Rect){c->x, c->y, e.l + c->w + e.r, e.t + c->h + e.b};
    d.from = (Rect){c->x, c->y, c->w, c->h};
    d.button = Button1;
    d.moved = d.keys = false;
    d.snap = FILL_NONE;
    return true;
}

void drag_start(Client *c, Part part, int rx, int ry)
{
    if (begin(c, part, rx, ry, 1, 1, false) && part == PART_CLOSE) {
        c->close_down = true;
        frame_draw(c);
    }
}

/* キーボードで動かす。resize が真なら右下の角を動かす */
void drag_start_keys(Client *c, bool resize)
{
    if (d.c || c->fullscreen || c->unmanaged_type || (resize && c->fixed)) return;
    if (!begin(c, resize ? PART_EDGE : PART_TITLE, 0, 0, 1, 1, true)) return;
    if (XGrabKeyboard(dpy, root, False, GrabModeAsync, GrabModeAsync, CurrentTime) != GrabSuccess) {
        drag_cancel();
        return;
    }
    d.keys = true;
    d.kx = d.ky = 0;
    show_outline(true);
}

/* サイズを変えるときの、中身の幅の下限 */
static int min_w(const Client *c)
{
    const Extents e = frame_extents(c);
    return c->type == FRAME_NORMAL ? MIN_FRAME_W * scale - e.l - e.r : 0;
}

/* n の num / den 倍。端数は 0 から遠いほうに丸める */
static int ratio(int n, int num, int den)
{
    const long long v = (long long)abs(n) * num;
    const int r = (int)((v + den - 1) / den);
    return n < 0 ? -r : r;
}

/* ポインターが (x, y) にあるときの、破線の位置。タイトルバーが画面の外に出て、つかめなくならないようにする */
static void title_place(int *x, int *y)
{
    const int keep = 16 * scale;
    *x += d.from.x - d.rx;
    *y += d.from.y - d.ry;
    if (*x > screen_w - keep) *x = screen_w - keep;
    if (*x < keep - d.r.w) *x = keep - d.r.w;
    if (*y > screen_h - keep) *y = screen_h - keep;
    if (*y < 0) *y = 0;
    client_reachable(d.r.w, x, y);  /* 離したときと同じ位置に出す */
}

static bool on_monitor(int x, int y)
{
    const Rect m = monitor_at(x, y);
    return x >= m.x && x < m.x + m.w && y >= m.y && y < m.y + m.h;
}

/* ポインターが画面の端にあるときの、広げ方。隣にモニターがある側は、そちらへ動かすときに通るので、端とみなさない */
static Fill at_edge(const Client *c, int rx, int ry, Rect *home)
{
    if (!conf.snap || d.keys || c->fixed || c->unmanaged_type) return FILL_NONE;
    const int near = 2 * scale;
    const Rect m = *home = monitor_at(rx, ry);
    if (!on_monitor(rx, ry)) return FILL_NONE;  /* モニターの間が空いている */
    if (rx < m.x + near && !on_monitor(m.x - 1, ry)) return FILL_LEFT;
    if (rx >= m.x + m.w - near && !on_monitor(m.x + m.w, ry)) return FILL_RIGHT;
    if (ry < m.y + near && !on_monitor(rx, m.y - 1)) return FILL_ALL;
    return FILL_NONE;
}

bool drag_key(KeySym k, unsigned int state)
{
    if (!d.c || !d.keys) return false;
    int step = (state & ShiftMask ? 1 : 8) * scale;
    const XSizeHints *s = &d.c->hints;
    int sx = step, sy = step;
    const int kx = d.kx, ky = d.ky;
    if (d.part == PART_EDGE && s->flags & PResizeInc) {  /* 端末では 1 文字ずつ */
        if (s->width_inc > sx) sx = s->width_inc;
        if (s->height_inc > sy) sy = s->height_inc;
    }
    switch (k) {
    case XK_Left: d.kx -= sx; break;
    case XK_Right: d.kx += sx; break;
    case XK_Up: d.ky -= sy; break;
    case XK_Down: d.ky += sy; break;
    case XK_Return: case XK_KP_Enter: drag_end(d.kx, d.ky); return true;
    case XK_Escape: drag_cancel(); return true;
    default: return true;
    }
    d.moved = true;
    const Rect old = d.r;
    drag_motion(d.kx, d.ky);
    if (d.part == PART_TITLE && d.r.x == old.x && d.r.y == old.y) {
        /* 上下に並んだモニターの境目では、タイトルバーが見えるところまで一度に移る。その先がなければ動かない */
        const int sx = (d.kx > kx) - (d.kx < kx), sy = (d.ky > ky) - (d.ky < ky);
        for (int gap = 16 * scale; gap <= screen_w + screen_h; gap += 16 * scale) {  /* モニターの間が空いていることもある */
            int x = kx + sx * gap, y = ky + sy * gap;
            title_place(&x, &y);
            if ((x - old.x) * sx <= 0 && (y - old.y) * sy <= 0) continue;
            drag_motion(kx + sx * gap, ky + sy * gap);
            break;
        }
    }
    if (d.part == PART_TITLE) {  /* 画面の端で止まった分を数えると、逆の向きに同じ回数だけ押すまで動かなくなる */
        d.kx = d.r.x - d.from.x;
        d.ky = d.r.y - d.from.y;
        return true;
    }
    const int dx = d.kx - kx, dy = d.ky - ky;
    if (d.r.w == old.w && d.r.h == old.h && aspect_valid(s) && d.from.w > 0 && d.from.h > 0) {
        /* 縦横比が決まっていると、片方だけを変えても元に戻される。もう片方も同じ割合で変える */
        if (dx) d.ky += ratio(dx, d.from.h, d.from.w);
        else d.kx += ratio(dy, d.from.w, d.from.h);
        drag_motion(d.kx, d.ky);
    }
    /* 刻みや縦横比に合わせて元の大きさになったときは、変わるところまで量をためる。
       最小や最大に達したときはためず、逆の向きのキーですぐに戻れるようにする */
    int w = d.from.w + d.kx, h = d.from.h + d.ky;
    const int rw = w, rh = h;
    const Extents e = frame_extents(d.c);
    /* 縦横比を守るために枠の最小の幅より狭くなっていれば、量もその幅では止めない */
    const int least = min_w(d.c);
    client_limit(d.c, d.r.w - e.l - e.r < least ? 0 : least, &w, &h);
    if (w == rw && h == rh) return true;
    const bool stuck = d.r.w == old.w && d.r.h == old.h;
    d.kx = (stuck ? d.r.w - e.l - e.r : w) - d.from.w;
    d.ky = (stuck ? d.r.h - e.t - e.b : h) - d.from.h;
    return true;
}

/* 自分で枠を描くアプリが、タイトルや縁をドラッグされたときに送ってくる */
void drag_request(Client *c, long rx, long ry, long dir, long button)
{
    static const int sx[8] = {-1, 0, 1, 1, 1, 0, -1, -1}, sy[8] = {-1, -1, -1, 0, 1, 1, 1, 0};
    if (dir == 11) {
        if (d.c == c) drag_cancel();
        return;
    }
    if (labs(rx) > 32767 || labs(ry) > 32767) return;  /* 画面の外。計算もあふれる */
    if (dir < 0 || dir > 10 || d.c || menu_active() || c->fullscreen || c->unmanaged_type) return;
    client_raise(c);
    if (c != active) return;
    if (dir >= 9) {
        drag_start_keys(c, dir == 9);
        return;
    }
    if (dir < 8 && c->fixed) return;
    if (!begin(c, dir == 8 ? PART_TITLE : PART_EDGE, rx, ry, dir == 8 ? 0 : sx[dir], dir == 8 ? 0 : sy[dir], true)) return;
    /* 届くまでにボタンが離されていれば、ButtonRelease はもう来ない */
    Window r, w;
    int x, y, wx, wy;
    unsigned int mask = 0;
    XQueryPointer(dpy, root, &r, &w, &x, &y, &wx, &wy, &mask);
    if (button < Button1 || button > Button3)  /* 知らせてこなければ、押されているものを探す */
        button = mask & Button1Mask ? Button1 : mask & Button2Mask ? Button2 : Button3;
    d.button = button;
    if (!(mask & Button1Mask << (button - Button1))) drag_cancel();
}

/* ポインターがここを通った。押した位置から離れれば、ドラッグとみなす */
void drag_passed(int rx, int ry)
{
    if (d.c && (abs(rx - d.rx) > SLOP * scale || abs(ry - d.ry) > SLOP * scale)) d.moved = true;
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
    drag_passed(rx, ry);
    if (!d.moved) return;
    if (d.part == PART_TITLE) {
        d.snap = at_edge(c, rx, ry, &d.home);
        if (d.snap) {
            d.r = client_fill_rect(c, d.snap, d.home);
            show_outline(true);
            return;
        }
        bool reshape = d.r.w != e.l + c->w + e.r || d.r.h != e.t + c->h + e.b;
        d.r.w = e.l + c->w + e.r;
        d.r.h = e.t + c->h + e.b;
        title_place(&rx, &ry);
        d.r.x = rx;
        d.r.y = ry;
        show_outline(reshape);
    } else {
        int w = d.from.w + d.sx * (rx - d.rx), h = d.from.h + d.sy * (ry - d.ry);
        d.want_w = w;
        d.want_h = h;
        client_constrain(c, min_w(c), &w, &h);
        d.r = (Rect){d.sx < 0 ? c->x + c->w - w : c->x, d.sy < 0 ? c->y + c->h - h : c->y, e.l + w + e.r, e.t + h + e.b};
        client_reachable(d.r.w, &d.r.x, &d.r.y);
        show_outline(true);
    }
}

static Client *finish(void)
{
    Client *c = d.c;
    if (d.outline) XDestroyWindow(dpy, d.outline);
    d.outline = None;
    d.c = NULL;
    if (d.grab) XUngrabPointer(dpy, CurrentTime);
    if (d.keys) XUngrabKeyboard(dpy, CurrentTime);
    d.grab = d.keys = false;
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
    if (d.part != PART_SIZE) last = NULL;
    if (d.part == PART_CLOSE) {
        bool close = c->close_down;
        c->close_down = false;
        frame_draw(c);
        if (close) client_close(c, last_time);
        return;
    }
    if (d.moved && d.snap) {
        client_fill(c, d.snap, &d.home);
        last = NULL;
    } else if (d.moved) {
        bool was = c->maximized;
        /* ドラッグの間に、アプリが大きさやヒントを変えていることがある */
        int w = c->w, h = c->h;
        if (d.part != PART_TITLE) {
            w = d.want_w;  /* 制約を 2 回当てはめると、丸めで破線とずれる */
            h = d.want_h;
            client_constrain(c, min_w(c), &w, &h);
        }
        if (w != c->w || h != c->h) c->maximized = FILL_NONE;  /* 動かしただけなら、元の大きさに戻せるようにしておく */
        client_place(c, d.r.x, d.r.y, w, h);
        client_keep_reachable(c);  /* モニターのすき間に置かれたとき */
        if (was && !c->maximized) ewmh_state(c);
        last = NULL;
    } else if (d.part == PART_SIZE) {
        if (last == c && (uint32_t)(last_time - last_click) < 500) {
            last = NULL;
            client_set_maximized(c, c->maximized == FILL_ALL ? FILL_NONE : FILL_ALL);
        } else {
            last = c;
            last_click = last_time;
        }
    }
}

/* ポインターが動いた。キーボードで動かしている間は関係ない */
void drag_pointer(int rx, int ry)
{
    if (!d.keys) drag_motion(rx, ry);
}

void drag_release(unsigned int button, int rx, int ry)
{
    if (!d.c) return;
    if (d.keys && button == Button1) drag_end(d.kx, d.ky);  /* キーボードで動かしている間のクリックは、Enter と同じ */
    else if (!d.keys && button == d.button) drag_end(rx, ry);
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
    if (d.c && ((d.part == PART_CLOSE && d.c != active) || client_blocked(d.c))) drag_cancel();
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
