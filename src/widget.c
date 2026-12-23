/* 付属アプリの部品。ボタン、スイッチ、スクロールバー、文章 */
#include "sxw.h"
#include <X11/Xutil.h>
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
    int page = s->page > 1 ? s->page - 1 : 1;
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
        s->next = app_now() + 400;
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
    long long left = s->next - app_now();
    return left > 0 ? left : 0;
}

/* 押し続けていて、時間が来ていれば動かす */
bool scroll_repeat(Scroll *s)
{
    if (scroll_wait(s) != 0) return false;
    step(s);
    s->next = app_now() + 50;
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

/* 押されたキー。s には入力された文字が入り、その長さを返す */
int app_key(const XEvent *e, char *s, int n, KeySym *k)
{
    XKeyEvent x = e->xkey;
    int len = XLookupString(&x, s, n - 1, k, NULL);
    s[len] = 0;
    return len;
}
