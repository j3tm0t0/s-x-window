/* ウィンドウ枠。寸法は docs/spec.md の「ウィンドウ枠」による */
#include "sxw.h"
#include <X11/extensions/shape.h>

Extents frame_extents(const Client *c)
{
    Extents e = {0, 0, 0, 0};
    switch (c->type) {
    case FRAME_NORMAL: e = (Extents){1, 1, TITLE_H, BAR_H}; break;
    case FRAME_FIXED: e = (Extents){1, 1, TITLE_H, 1}; break;
    case FRAME_DIALOG: e = (Extents){5, 4, DIALOG_TITLE_H, 4}; break;
    case FRAME_NONE: break;
    }
    return (Extents){e.l * scale, e.r * scale, e.t * scale, e.b * scale};
}

static int frame_width(const Client *c)
{
    Extents e = frame_extents(c);
    return e.l + c->w + e.r;
}

static void draw_close(Canvas *v, int x, int y, bool down)
{
    fill(v, x, y, x + 13, y + 13, K);
    fill(v, x, y, x + 12, y + 12, down ? K : D);
    fill(v, x, y, x + 11, y + 11, down ? D : W);
    fill(v, x + 1, y + 1, x + 11, y + 11, down ? D : L);
    for (int i = 0; i < 8; i++) {
        int a = x + 2 + i, b = x + 9 - i;
        if (!down) {
            dot(v, a + 2, y + 3 + i, W);
            dot(v, b + 2, y + 3 + i, W);
        }
    }
    for (int i = 0; i < 8; i++) {
        int a = x + 2 + i, b = x + 9 - i;
        if (!down) {
            dot(v, a + 1, y + 3 + i, D);
            dot(v, b + 1, y + 3 + i, D);
        }
    }
    for (int i = 0; i < 8; i++) {
        dot(v, x + 2 + i, y + 3 + i, down ? L : K);
        dot(v, x + 9 - i, y + 3 + i, down ? L : K);
    }
}

/* タイトルを書く板の左端と右端 */
static void plate(const Client *c, int w, int *p, int *q)
{
    int tw = text_width(c->title);
    if (tw < 12) tw = 12;
    *p = 58;
    *q = w - 64;
    if (c->type != FRAME_NORMAL || *q - *p < tw + 8) {
        int np = 9, nq = w - 25;
        if (c->type == FRAME_NORMAL && nq - np > tw + 8) {
            /* 文字が入るところまで、左右を同じだけ広げる */
            int need = tw + 8 - (*q - *p);
            int grow = (need + 1) / 2;
            np = *p - grow < 9 ? 9 : *p - grow;
            nq = np + (*q - *p) + need;
            if (nq > w - 25) nq = w - 25, np = nq - (*q - *p) - need;
        }
        *p = np;
        *q = nq;
    }
}

static void draw_title(const Client *c, bool active)
{
    int fw = frame_width(c), w = fw / scale;
    Canvas v = canvas_new(w, TITLE_H, K);
    fill(&v, 1, 1, w - 2, 1, W);
    fill(&v, 1, 2, w - 3, 2, W);
    fill(&v, w - 2, 2, w - 2, 2, D);
    fill(&v, 1, 3, w - 2, 19, D);
    fill(&v, 1, 3, 1, 19, W);
    fill(&v, 2, 3, 2, 18, W);
    dot(&v, 1, 21, L);
    int p, q;
    plate(c, w, &p, &q);
    if (q - p >= 12) {
        fill(&v, p, 4, q - 1, 4, K);
        fill(&v, p, 5, p, 20, K);
        fill(&v, p + 1, 5, q - 2, 5, D);
        fill(&v, p + 1, 6, p + 1, 20, D);
        fill(&v, p + 2, 6, q - 2, 19, active ? W : D);
        fill(&v, p + 2, 20, q, 20, L);
        fill(&v, q - 1, 5, q - 1, 19, L);
        fill(&v, q, 5, q, 19, W);
        int room = q - p - 5, tw = text_width(c->title);
        int x = tw < room ? p + 2 + (room - tw) / 2 : p + 3;
        text(&v, x, 7, room - 1, c->title, K);
    }
    if (active) draw_close(&v, w - 17, 5, c->close_down);
    blit(&v, c->frame, 0, 0, fw - w * scale);
    canvas_free(&v);
}

static void draw_bar(const Client *c, int y)
{
    static const char *const box[16] = {  /* 四隅を向いた矢印 */
        "................", ".######..######.", ".#####....#####.", ".####......####.",
        ".#####....#####.", ".##.###..###.##.", ".#...##..##...#.", "................",
        "................", ".#...##..##...#.", ".##.###..###.##.", ".#####....#####.",
        ".####......####.", ".#####....#####.", ".######..######.", "................",
    };
    int fw = frame_width(c), w = fw / scale;
    Canvas v = canvas_new(w, BAR_H, K);
    fill(&v, 1, 0, w - 22, 15, W);
    for (int j = 1; j <= 14; j++)
        for (int i = 2; i <= w - 23; i++) {
            bool light = i == 2 || (i > 4 - (j & 1) && j > 2 && (i + j) % 2 == 0);
            dot(&v, i, j, light ? L : D);
        }
    int x = w - 19;
    fill(&v, x, 0, x + 17, 17, D);
    fill(&v, x, 0, x + 16, 16, W);
    fill(&v, x + 1, 1, x + 16, 16, L);
    fill(&v, x + 17, 0, x + 17, 0, W);
    for (int j = 0; j < 16; j++)
        for (int i = 0; i < 16; i++)
            if (box[j][i] == '#') dot(&v, x + 1 + i, 1 + j, K);
    blit(&v, c->frame, 0, y, fw - w * scale);
    canvas_free(&v);
}

static void draw_dialog(const Client *c)
{
    int fw = frame_width(c), w = fw / scale, pad = fw - w * scale;
    Extents e = frame_extents(c);

    Canvas v = canvas_new(w, DIALOG_TITLE_H, L);
    fill(&v, 0, 0, w - 1, 0, K);
    fill(&v, 1, 1, w - 3, 1, W);
    fill(&v, 3, 19, w - 5, 19, D);
    fill(&v, 3, 20, w - 5, 21, K);
    fill(&v, 3, 22, w - 5, 22, D);
    dot(&v, 3, 22, K);
    fill(&v, w - 4, 20, w - 4, 22, W);
    fill(&v, 0, 0, 0, 22, K);
    fill(&v, 1, 1, 1, 22, W);
    fill(&v, w - 2, 1, w - 1, 22, K);
    int room = w - 8, tw = text_width(c->title);
    text(&v, tw < room ? 3 + (room - tw) / 2 : 4, 4, tw > room ? room - 1 : room, c->title, c == active ? K : D);
    blit(&v, c->frame, 0, 0, pad);
    canvas_free(&v);

    static const enum color left[5] = {K, W, L, K, D}, right[4] = {W, L, K, K};
    GC gc = XCreateGC(dpy, c->frame, 0, NULL);
    for (int i = 0; i < 5; i++) {
        XSetForeground(dpy, gc, pixel[left[i]]);
        XFillRectangle(dpy, c->frame, gc, i * scale, e.t, scale, c->h);
    }
    for (int i = 0; i < 4; i++) {
        XSetForeground(dpy, gc, pixel[right[i]]);
        XFillRectangle(dpy, c->frame, gc, e.l + c->w + i * scale, e.t, scale, c->h);
    }
    XFreeGC(dpy, gc);

    v = canvas_new(w, 4, K);
    fill(&v, 1, 0, w - 4, 0, W);
    dot(&v, w - 3, 0, L);
    fill(&v, 1, 1, w - 3, 1, D);
    blit(&v, c->frame, 0, e.t + c->h, pad);
    canvas_free(&v);
}

void frame_draw(const Client *c)
{
    if (!c->frame) return;
    Extents e = frame_extents(c);
    GC gc = XCreateGC(dpy, c->frame, 0, NULL);
    /* 形を持つアプリ (xeyes など) の、形の外側を塗る。アプリの表示には重ならない */
    XSetForeground(dpy, gc, pixel[L]);
    XFillRectangle(dpy, c->frame, gc, e.l, e.t, c->w, c->h);
    XSetForeground(dpy, gc, pixel[K]);
    if (c->type == FRAME_NONE || c->type == FRAME_DIALOG) XFreeGC(dpy, gc);
    if (c->type == FRAME_NONE) return;
    if (c->type == FRAME_DIALOG) {
        draw_dialog(c);
        return;
    }
    draw_title(c, c == active);
    XFillRectangle(dpy, c->frame, gc, 0, e.t, e.l, c->h);
    XFillRectangle(dpy, c->frame, gc, e.l + c->w, e.t, e.r, c->h);
    if (c->type == FRAME_FIXED) XFillRectangle(dpy, c->frame, gc, 0, e.t + c->h, e.l + c->w + e.r, e.b);
    XFreeGC(dpy, gc);
    if (c->type == FRAME_NORMAL) draw_bar(c, e.t + c->h);
}

/* ダイアログの影は右下に 1 ドットずれるので、右上と左下の角を抜く */
void frame_shape(const Client *c)
{
    Extents e = frame_extents(c);
    int w = e.l + c->w + e.r, h = e.t + c->h + e.b;
    if (c->type == FRAME_DIALOG) {
        XRectangle r[3] = {
            {0, 0, w - scale, scale}, {0, scale, w, h - 2 * scale}, {scale, h - scale, w - scale, scale}};
        XShapeCombineRectangles(dpy, c->frame, ShapeBounding, 0, 0, r, 3, ShapeSet, YXBanded);
    } else if (c->type == FRAME_NONE && c->shaped) {  /* アプリの形のまま、後ろが見えるようにする */
        trap_errors();
        XShapeCombineShape(dpy, c->frame, ShapeBounding, 0, 0, c->win, ShapeBounding, ShapeSet);
        untrap_errors();
    } else {
        XShapeCombineMask(dpy, c->frame, ShapeBounding, 0, 0, None, ShapeSet);
    }
    /* クリックを受け取らない部分も、枠のないウィンドウではアプリに合わせ、後ろに届くようにする */
    if (c->type == FRAME_NONE) {
        trap_errors();
        XShapeCombineShape(dpy, c->frame, ShapeInput, 0, 0, c->win, ShapeInput, ShapeSet);
        untrap_errors();
    } else {
        XShapeCombineMask(dpy, c->frame, ShapeInput, 0, 0, None, ShapeSet);
    }
}

Part frame_part(const Client *c, int px, int py)
{
    Extents e = frame_extents(c);
    int fw = e.l + c->w + e.r;
    if (c->type == FRAME_NONE || px < 0 || px >= fw || py < 0) return PART_NONE;
    if (py < e.t) {
        int x = (fw - px - 1) / scale, y = py / scale;  /* x は右端から */
        if (c->type != FRAME_DIALOG && x >= 3 && x <= 16 && y >= 5 && y <= 18) return PART_CLOSE;
        return PART_TITLE;
    }
    if (c->type == FRAME_NORMAL && py >= e.t + c->h && py < e.t + c->h + 18 * scale && px >= fw - 19 * scale &&
        px < fw - scale)
        return PART_SIZE;
    return PART_NONE;
}
