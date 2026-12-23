/* クリップボード。中身を見るだけで、変えない */
#include "sxw.h"
#include <X11/keysym.h>
#include <X11/Xatom.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TOP 34          /* 中身を描く位置 */
#define PITCH 14        /* 行の間隔 */
#define LIMIT (1 << 20) /* 読み込む大きさの上限 */

enum { LIST, TEXT, HEX };
static const struct { int x, text_x; const char *label; } mode_key[] = {
    [LIST] = {22, 9, "リスト表示"}, [TEXT] = {98, 91, "内容表示"}, [HEX] = {168, 160, "16進表示"},
};

static int cw = 256, ch = 143;  /* 論理ドット */
static int mode = TEXT;
static char *data;              /* 中身。リストでは、種類の名前を 1 行ずつ並べたもの */
static size_t len;
static const char *note = "";   /* data がないときに出す文 */
static char **line;
static int nline, line_cap;
static Scroll bar;

static int per_row(void) { return cw - 26 >= 71 * 6 ? 16 : 8; }

static bool add_line(char *p)
{
    if (nline + 1 >= line_cap) {
        int cap = line_cap ? line_cap * 2 : 256;
        char **q = realloc(line, cap * sizeof *q);
        if (!q) return false;
        line = q;
        line_cap = cap;
    }
    line[nline++] = p;
    line[nline] = data + len;
    return true;
}

/* 行に分け、スクロールバーを合わせる */
static void layout(void)
{
    nline = 0;
    int total;
    if (mode == HEX) total = (len + per_row() - 1) / per_row();
    else {
        for (char *p = data; p && p < data + len;) {
            if (!add_line(p)) break;
            p = (char *)app_wrap(p, data + len, cw - 30);
        }
        total = nline;
    }
    bar.r = (Rect){cw - 18, TOP, SCROLL_W, ch - TOP - 2};
    bar.total = total;
    bar.page = (ch - TOP - 4) / PITCH;
    if (bar.page < 1) bar.page = 1;
    scroll_to(&bar, bar.pos);
}

static void draw(Window w)
{
    Canvas v = canvas_new(cw, ch, L);
    fill(&v, 2, 0, cw - 1, 0, D);
    for (int i = LIST; i <= HEX; i++) {
        app_text(&v, mode_key[i].text_x, 4, mode_key[i].label);
        app_switch(&v, mode_key[i].x, 20, i == mode);
    }
    fill(&v, 0, 31, cw - 1, 31, W);
    fill(&v, 0, 32, cw - 1, 32, K);
    if (!data) text(&v, 6, TOP + 3, cw - 30, note, D);
    for (int i = 0; i < bar.page && bar.pos + i < bar.total; i++) {
        int y = TOP + 3 + PITCH * i, at = bar.pos + i;
        if (mode != HEX) {
            app_line(&v, 6, y, line[at], line[at + 1], K);
            continue;
        }
        int n = per_row();
        size_t from = (size_t)at * n;
        char s[128];
        int p = snprintf(s, sizeof s, "%05zX", from);
        for (int j = 0; j < n; j++)
            p += from + j < len ? snprintf(s + p, sizeof s - p, " %02X", (unsigned char)data[from + j])
                                : snprintf(s + p, sizeof s - p, "   ");
        s[p++] = ' ';
        for (int j = 0; j < n && from + j < len; j++) {
            unsigned char c = data[from + j];
            s[p++] = c >= 0x20 && c < 0x7f ? c : '.';
        }
        s[p] = 0;
        text(&v, 4, y, cw - 22, s, K);
    }
    scroll_draw(&v, &bar);
    blit(&v, w, 0, 0, 0);
    canvas_free(&v);
}

/* 届いたものを d と n に入れる。文字列でなければ、why に理由を入れる */
static void receive(const XEvent *e, char **d, size_t *n, const char **why)
{
    *d = NULL;
    *n = 0;
    *why = XGetSelectionOwner(dpy, XInternAtom(dpy, "CLIPBOARD", False)) == None ? "何も入っていない" : "文字列ではない";
    if (e->xselection.property == None) return;
    Atom type;
    int fmt;
    unsigned long count, rest;
    unsigned char *p = NULL;
    if (XGetWindowProperty(dpy, e->xselection.requestor, e->xselection.property, 0, LIMIT / 4, True, AnyPropertyType, &type,
                           &fmt, &count, &rest, &p) != Success || !p)
        return;
    if (rest || type == XInternAtom(dpy, "INCR", False)) *why = "大きすぎて表示できない";
    else if (fmt == 8 && type == UTF8_STRING && e->xselection.target == UTF8_STRING) {
        if ((*d = malloc(count + 1))) {
            memcpy(*d, p, *n = count);
            (*d)[count] = 0;
        }
    } else if (fmt == 32 && type == XA_ATOM) {
        size_t size = 0;
        FILE *f = open_memstream(d, &size);
        for (unsigned long i = 0; f && i < count; i++) {
            trap_errors();
            char *name = XGetAtomName(dpy, ((Atom *)p)[i]);
            if (!untrap_errors() && name) fprintf(f, "%s\n", name);
            if (name) XFree(name);
        }
        if (f) fclose(f);
        *n = size;
    }
    XFree(p);
}

static void request(Window w)
{
    app_request(w, mode == LIST ? XInternAtom(dpy, "TARGETS", False) : UTF8_STRING, CurrentTime);
}

int clipboard_main(void)
{
    Window w = app_window("clipboard", "クリップボード", cw, ch, APP_NORMAL);
    app_resizable(w, 210, 110);
    XMapWindow(dpy, w);
    layout();
    long long next = 0;  /* 次に中身を調べる時刻 */
    for (;;) {
        XEvent e;
        int wait = scroll_wait(&bar);
        long long rest = next - app_now();
        if (rest <= 0) {  /* 中身が変わったかどうかを、1 秒ごとに調べる */
            request(w);
            next = app_now() + 1000;
            rest = 1000;
        }
        bool got = app_event(&e, wait >= 0 && wait < rest ? wait : rest);
        if (scroll_repeat(&bar)) draw(w);
        if (!got) continue;
        if (app_closed(&e)) break;
        if (scroll_event(&bar, &e)) {
            draw(w);
            continue;
        }
        if (e.type == Expose && !e.xexpose.count) draw(w);
        if (e.type == ConfigureNotify && (e.xconfigure.width / scale != cw || e.xconfigure.height / scale != ch)) {
            cw = e.xconfigure.width / scale;
            ch = e.xconfigure.height / scale;
            layout();
            draw(w);
        }
        if (e.type == SelectionNotify && (e.xselection.target == UTF8_STRING) == (mode != LIST)) {
            char *d;
            size_t n;
            const char *why;
            receive(&e, &d, &n, &why);
            if (!d == !data && n == len && (d ? !memcmp(d, data, n) : !strcmp(why, note))) free(d);
            else {
                free(data);
                data = d;
                len = n;
                note = why;
                bar.pos = 0;
                layout();
                draw(w);
            }
        }
        int to = mode;
        if (e.type == KeyPress) {
            KeySym k = XLookupKeysym(&e.xkey, 0);
            if (k == XK_Escape) break;
            int by = k == XK_Up ? -1 : k == XK_Down ? 1 : k == XK_Page_Up ? -bar.page : k == XK_Page_Down ? bar.page
                     : k == XK_Home ? -bar.total : k == XK_End ? bar.total : 0;
            if (k == XK_Tab) to = (mode + 1) % 3;
            if (by) {
                scroll_to(&bar, bar.pos + by);
                draw(w);
            }
        }
        if (e.type == ButtonPress && e.xbutton.button == Button1)
            for (int i = LIST; i <= HEX; i++) {
                Rect r = {mode_key[i].x - 14, 2, 60, 28};
                if (app_in(&r, e.xbutton.x, e.xbutton.y)) to = i;
            }
        if (to != mode) {
            bool other = (to == LIST) != (mode == LIST);
            mode = to;
            bar.pos = 0;
            if (other) {  /* 種類の一覧と中身は別に求める */
                free(data);
                data = NULL;
                len = 0;
                note = "";
                request(w);
            }
            layout();
            draw(w);
        }
    }
    XCloseDisplay(dpy);
    return 0;
}
