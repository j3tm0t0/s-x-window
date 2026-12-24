/* 付属アプリの部品。ボタン、スイッチ、スクロールバー、文章 */
#include "sxw.h"
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 文字の付いたボタン。右と下の 1 ドットは影 */
void app_button(Canvas *v, const Rect *r, const char *label, bool down)
{
    int x1 = r->x + r->w - 1, y1 = r->y + r->h - 1;
    fill(v, r->x + 1, r->y + 1, x1, y1, K);
    fill(v, r->x, r->y, x1 - 1, y1 - 1, down ? K : W);
    fill(v, r->x + 1, r->y + 1, x1 - 2, y1 - 2, K);
    fill(v, r->x + 2, r->y + 2, x1 - 2, y1 - 2, D);
    int tw = text_width(label), x = r->x + (r->w - tw) / 2, y = r->y + (r->h - 11) / 2;
    text(v, x + 1, y + 1, tw, label, K);
    text(v, x, y, tw, label, W);
}

/* 右下に明るい影の付いた文字 */
void app_text(Canvas *v, int x, int y, const char *s)
{
    int w = text_width(s);
    text(v, x + 1, y + 1, w, s, W);
    text(v, x, y, w, s, K);
}

/* へこんだ線の囲み。x1 と y1 は影を含む */
void app_groove(Canvas *v, int x0, int y0, int x1, int y1)
{
    fill(v, x0 + 1, y0 + 1, x1, y1, D);
    fill(v, x0, y0, x1 - 1, y1 - 1, W);
    fill(v, x0 + 1, y0 + 1, x1 - 2, y1 - 2, D);
    fill(v, x0 + 2, y0 + 2, x1 - 2, y1 - 2, L);
}

void app_switch(Canvas *v, int x, int y, bool on)
{
    fill(v, x + 1, y + 1, x + 31, y + 8, W);
    fill(v, x, y, x + 30, y + 7, K);
    fill(v, x + 2, y + 2, x + 29, y + 6, D);
    fill(v, x + 30, y + 1, x + 31, y + 8, W);
    fill(v, x + 1, y + 7, x + 30, y + 7, W);
    dot(v, x + 1, y + 7, D);
    dot(v, x + 30, y + 1, D);
    if (!on) return;
    fill(v, x + 4, y + 1, x + 27, y + 7, K);  /* 出っ張ったつまみ */
    fill(v, x + 4, y + 1, x + 26, y + 5, W);
    fill(v, x + 5, y + 2, x + 26, y + 5, L);
    fill(v, x + 5, y + 6, x + 26, y + 6, D);
    static const char *const o[] = {".##.", "#..#", "#..#", ".##."}, *const n[] = {"###.", "#..#", "#..#", "#..#"};
    for (int j = 0; j < 4; j++)
        for (int i = 0; i < 4; i++) {
            if (o[j][i] == '#') dot(v, x + 9 + i, y + 2 + j, K);
            if (n[j][i] == '#') dot(v, x + 18 + i, y + 2 + j, K);
        }
}

/* ---- 縦のスクロールバー。つまみの大きさは変わらず、上半分と下半分が 1 行ずつ動かすボタンを兼ねる ---- */

#define THUMB 48

static int last(const Scroll *s) { return s->total > s->page ? s->total - s->page : 0; }
static int thumb(const Scroll *s) { return s->r.h < THUMB + 8 ? s->r.h / 2 : THUMB; }

static int thumb_y(const Scroll *s)
{
    int room = s->r.h - thumb(s);
    return s->r.y + (last(s) ? (long)room * s->pos / last(s) : room / 2);
}

static void track(Canvas *v, int x, int y0, int y1)
{
    if (y1 - y0 < 1) return;
    fill(v, x, y0, x + SCROLL_W - 1, y1, W);
    fill(v, x + 1, y0 + 1, x + SCROLL_W - 2, y1 - 1, D);
    for (int y = y0 + 3; y < y1 - 1; y++)
        for (int i = 3; i < SCROLL_W - 2; i++)
            if ((i + y) & 1) dot(v, x + i, y, L);
}

static void arrow(Canvas *v, int cx, int y, int h, bool down)
{
    for (int j = 0; j < h; j++) {
        int w = j * 4 / h, yy = down ? y + h - 1 - j : y + j;
        for (int i = -w; i <= w; i++) dot(v, cx + i + 2, yy + 1, D);
    }
    for (int j = 0; j < h; j++) {
        int w = j * 4 / h, yy = down ? y + h - 1 - j : y + j;
        for (int i = -w; i <= w; i++) dot(v, cx + i, yy, i == -w || i == w || j == h - 1 ? K : L);
    }
}

void scroll_draw(Canvas *v, const Scroll *s)
{
    int x = s->r.x, y0 = thumb_y(s), h = thumb(s), y1 = y0 + h - 1, bottom = s->r.y + s->r.h - 1;
    fill(v, x + 2, s->r.y + 2, x + SCROLL_W + 1, bottom + 2, K);
    track(v, x, s->r.y, y0);
    track(v, x, y1, bottom);
    fill(v, x, y0, x + SCROLL_W - 1, y1, W);
    fill(v, x + 1, y0 + 1, x + SCROLL_W - 2, y1 - 1, K);
    if (!last(s)) {
        fill(v, x + 3, y0 + 3, x + SCROLL_W - 3, y1 - 1, D);
        return;
    }
    int mid = (y0 + y1) / 2;
    fill(v, x + 3, y0 + 2, x + SCROLL_W - 3, y1 - 1, W);
    fill(v, x + 3, y0 + 2, x + 3, y1 - 1, L);
    fill(v, x + 3, mid, x + SCROLL_W - 3, mid, L);
    if (s->held == SCROLL_UP) fill(v, x + 4, y0 + 2, x + SCROLL_W - 3, mid - 1, L);
    if (s->held == SCROLL_DOWN) fill(v, x + 4, mid + 1, x + SCROLL_W - 3, y1 - 1, L);
    int ah = h / 2 - 10;
    if (ah < 4) return;
    arrow(v, x + 7, y0 + 5, ah, false);
    arrow(v, x + 7, mid + 4, ah, true);
}

void scroll_to(Scroll *s, int pos)
{
    s->pos = pos > last(s) ? last(s) : pos;
    if (s->pos < 0) s->pos = 0;
}

static void step(Scroll *s)
{
    int page = s->page > 1 ? s->page : 1;
    switch (s->held) {
    case SCROLL_UP: scroll_to(s, s->pos - 1); break;
    case SCROLL_DOWN: scroll_to(s, s->pos + 1); break;
    case SCROLL_PAGE_UP:
        if (s->y < thumb_y(s)) scroll_to(s, s->pos - page);
        break;
    case SCROLL_PAGE_DOWN:
        if (s->y >= thumb_y(s) + thumb(s)) scroll_to(s, s->pos + page);
        break;
    default: break;
    }
}

bool scroll_event(Scroll *s, const XEvent *e)
{
    if (e->type == ButtonPress && (e->xbutton.button == Button4 || e->xbutton.button == Button5)) {
        scroll_to(s, s->pos + (e->xbutton.button == Button4 ? -3 : 3));
        return true;
    }
    if (e->type == ButtonPress && e->xbutton.button == Button1 && app_in(&s->r, e->xbutton.x, e->xbutton.y)) {
        int y = e->xbutton.y / scale, t = thumb_y(s);
        if (!last(s)) return true;
        s->y = s->pressed_y = y;
        s->grab = y - t;
        s->held = y < t ? SCROLL_PAGE_UP : y >= t + thumb(s) ? SCROLL_PAGE_DOWN
                  : y < t + thumb(s) / 2 ? SCROLL_UP : SCROLL_DOWN;
        step(s);
        s->next = now_ms() + 400;
        return true;
    }
    if (s->held == SCROLL_IDLE) return false;
    if (e->type == ButtonRelease && e->xbutton.button == Button1) {
        s->held = SCROLL_IDLE;
        return true;
    }
    if (e->type != MotionNotify) return false;
    s->y = e->xmotion.y / scale;
    int moved = s->y - s->pressed_y;
    if ((s->held == SCROLL_UP || s->held == SCROLL_DOWN) && (moved > 3 || moved < -3)) s->held = SCROLL_DRAG;
    if (s->held == SCROLL_DRAG) {
        int room = s->r.h - thumb(s);
        if (room > 0) scroll_to(s, ((s->y - s->grab - s->r.y) * (long)last(s) + room / 2) / room);
    }
    return true;
}

/* 押し続けたときに、次に動かすまでのミリ秒。動かさないなら -1 */
int scroll_wait(const Scroll *s)
{
    if (s->held == SCROLL_IDLE || s->held == SCROLL_DRAG) return -1;
    long long left = s->next - now_ms();
    return left > 0 ? left : 0;
}

/* 押し続けていて、時間が来ていれば動かす */
bool scroll_repeat(Scroll *s)
{
    if (scroll_wait(s) != 0) return false;
    step(s);
    s->next = now_ms() + 50;
    return true;
}

/* ---- 文章 ---- */

#define TAB 48

/* 幅 w に収まるところで折り返す。次の行の先頭を返す。改行はその行に含める。s < end であること */
const char *app_wrap(const char *s, const char *end, int w)
{
    const char *p = s;
    int x = 0;
    while (p < end) {
        const char *q = p;
        if (*p == '\n') return p + 1;
        int cw = text_next(&q);
        if (*p == '\t') cw = TAB - x % TAB;
        if (x + cw > w && p > s) return p;
        x += cw;
        p = q > end ? end : q;
    }
    return p;
}

void app_line(Canvas *v, int x, int y, const char *s, const char *end, enum color c)
{
    int x0 = x;
    while (s < end && *s != '\n') {
        const char *q = s;
        int cw = text_next(&q);
        char one[8] = {0};
        if (*s == '\t') cw = TAB - (x - x0) % TAB;
        else if ((unsigned char)*s >= 0x20) {
            memcpy(one, s, q - s < 7 ? q - s : 7);
            text(v, x, y, cw, one, c);
        }
        x += cw;
        s = q;
    }
}

/* ---- 文字の入力 ---- */

static XIM im;
static XIC ic;
static Window ic_window;

/* w で日本語入力を使えるようにする。w が入力を受け取るウィンドウになる */
void app_input(Window w)
{
    if (!im) {
        XSetLocaleModifiers("");
        im = XOpenIM(dpy, NULL, NULL, NULL);
        if (!im) return;
    }
    if (ic) XDestroyIC(ic);
    ic = XCreateIC(im, XNInputStyle, XIMPreeditNothing | XIMStatusNothing, XNClientWindow, w, XNFocusWindow, w, NULL);
    ic_window = w;
    if (!ic) return;
    long mask = 0;
    XWindowAttributes a;
    XGetICValues(ic, XNFilterEvents, &mask, NULL);
    XGetWindowAttributes(dpy, w, &a);
    XSelectInput(dpy, w, a.your_event_mask | mask);
    XSetICFocus(ic);
}

/* 押されたキー。s には入力された文字 (UTF-8) が入り、その長さを返す */
int app_key(const XEvent *e, char *s, int n, KeySym *k)
{
    XKeyEvent x = e->xkey;
    int len;
    *k = NoSymbol;
    if (ic && x.window == ic_window) {
        Status st;
        len = Xutf8LookupString(ic, &x, s, n - 1, k, &st);
        if (st == XBufferOverflow || st == XLookupNone || st == XLookupKeySym) len = 0;
    } else {
        len = XLookupString(&x, s, n - 1, k, NULL);
        if (len == 1 && (unsigned char)*s >= 0x80) len = 0;
    }
    s[len] = 0;
    return len;
}

static size_t prev(const char *s, size_t i)
{
    do i--;
    while (i && (s[i] & 0xc0) == 0x80);
    return i;
}

static size_t next(const char *s, size_t i)
{
    do i++;
    while ((s[i] & 0xc0) == 0x80);
    return i;
}

void field_set(Field *f, const char *s)
{
    snprintf(f->s, sizeof f->s, "%s", s);
    size_t n = strlen(f->s);  /* 途中で切れた文字は捨てる */
    if (strlen(s) != n) {
        n = prev(f->s, n);
        f->s[n] = 0;
    }
    f->at = n;
    f->all = false;
}

void field_insert(Field *f, const char *s)
{
    char clean[sizeof f->s];
    size_t n = 0;
    for (; *s && n + 1 < sizeof clean; s++)
        if ((unsigned char)*s >= 0x20 && *s != 0x7f) clean[n++] = *s;
    if ((*s & 0xc0) == 0x80) {  /* 入りきらずに、文字の途中で切れた */
        while (n && (clean[n - 1] & 0xc0) == 0x80) n--;
        if (n) n--;
    }
    if (f->all) *f->s = 0, f->at = 0;
    f->all = false;
    size_t len = strlen(f->s);
    if (len + n >= sizeof f->s) return;
    memmove(f->s + f->at + n, f->s + f->at, len - f->at + 1);
    memcpy(f->s + f->at, clean, n);
    f->at += n;
}

/* キーを受け取る。使ったら true */
bool field_key(Field *f, Window w, const XEvent *e)
{
    char s[4096];
    KeySym k;
    int n = app_key(e, s, sizeof s, &k);
    if (e->xkey.state & ControlMask) {
        k = XLookupKeysym((XKeyEvent *)&e->xkey, 0);
        if (k == XK_a) f->all = *f->s;
        else if (k == XK_c) app_copy(w, f->s, e->xkey.time);
        else if (k == XK_v) {
            char *p = app_paste(w, e->xkey.time);
            if (p) field_insert(f, p);
            free(p);
        } else return false;
        return true;
    }
    size_t len = strlen(f->s);
    bool all = f->all;
    f->all = false;
    switch (k) {
    case XK_Left: f->at = all ? 0 : f->at ? prev(f->s, f->at) : 0; return true;
    case XK_Right: f->at = all ? len : f->s[f->at] ? next(f->s, f->at) : f->at; return true;
    case XK_Home: f->at = 0; return true;
    case XK_End: f->at = len; return true;
    case XK_BackSpace: case XK_Delete:
        if (all) field_set(f, "");
        else {
            size_t a = f->at, b = f->at;
            if (k == XK_BackSpace && a) a = prev(f->s, a);
            if (k == XK_Delete && f->s[b]) b = next(f->s, b);
            memmove(f->s + a, f->s + b, len - b + 1);
            f->at = a;
        }
        return true;
    }
    f->all = all;
    if (n < 1 || (unsigned char)*s < 0x20 || *s == 0x7f || e->xkey.state & Mod1Mask) return false;
    field_insert(f, s);
    return true;
}

/* 1 行の入力欄。r は囲みを含む。高さは 18 */
void field_draw(Canvas *v, const Rect *r, const Field *f, bool focus)
{
    int x1 = r->x + r->w - 1, y1 = r->y + r->h - 1, room = r->w - 8;
    fill(v, r->x, r->y, x1, y1, W);
    fill(v, r->x, r->y, x1 - 1, y1 - 1, K);
    fill(v, r->x + 1, r->y + 1, x1 - 1, y1 - 1, W);
    char left[sizeof f->s];
    memcpy(left, f->s, f->at);
    left[f->at] = 0;
    const char *from = f->s;
    int skip = 0, at = text_width(left);
    while (at - skip > room - 4 && *from) skip += text_next(&from);  /* カーソルが見えるように送る */
    int y = r->y + (r->h - 12) / 2;
    if (f->all && focus) fill(v, r->x + 4, y, r->x + 3 + (text_width(from) < room ? text_width(from) : room), y + 11, K);
    text(v, r->x + 4, y, room, from, f->all && focus ? W : K);
    if (focus && !f->all) fill(v, r->x + 4 + at - skip, y, r->x + 5 + at - skip, y + 11, K);
}

/* 押した位置にカーソルを置く */
void field_press(Field *f, const Rect *r, int px)
{
    int x = px / scale - r->x - 4;
    const char *p = f->s;
    f->all = false;
    while (*p) {
        const char *q = p;
        int w = text_next(&q);
        if (x < w / 2) break;
        x -= w;
        p = q;
    }
    f->at = p - f->s;
}
