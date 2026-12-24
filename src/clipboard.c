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

/* 中身を調べ、変わっていれば読み直す。読み直したら true */
static bool check(Window w, bool force)
{
    static Window owner = 1;
    static long stamp;
    static bool failed[2];  /* 前に返事がなかった。中身と、種類の一覧 */
    static long long big[2];  /* 大きすぎたものを受け取り直すまでの間。中身と、種類の一覧 */
    static long long rest[2];  /* 返事をしない持ち主には、間を空けて尋ねる */
    Window now = XGetSelectionOwner(dpy, XInternAtom(dpy, "CLIPBOARD", False));
    const int k = mode == LIST;
    if (now == owner && failed[k] && now_ms() < rest[k]) {
        if (!force) return false;
        free(data);
        data = NULL;
        len = 0;
        note = "返事がない";
        layout();
        return true;
    }
    long at = 0;
    Fetched f = {0};
    static bool timeless;  /* TIMESTAMP に返事をしない持ち主。中身だけを求める */
    if (now != owner) timeless = false;
    FetchStatus r = now == None || timeless ? FETCH_REFUSED
                    : app_fetch(w, XInternAtom(dpy, "TIMESTAMP", False), 64, CurrentTime, &f);
    const bool late = r == FETCH_TIMEOUT;  /* 待ちを重ねないように、中身は次に調べるときに求める */
    if (late) timeless = true;
    if (r == FETCH_OK && f.type == XA_INTEGER && f.format == 32 && f.len == sizeof at) memcpy(&at, f.data, sizeof at);
    free(f.data);
    if (!force && !failed[k] && now == owner && at == stamp && (at || now == None)) return false;
    if (now != owner || at != stamp) big[0] = big[1] = 0, failed[0] = failed[1] = false;
    owner = now;
    stamp = at;

    char *d = NULL;
    size_t n = 0;
    const char *why = mode == LIST ? "種類が分からない" : "文字列ではない";
    f = (Fetched){0};
    if (now == None) why = "何も入っていない";
    else if (now_ms() < big[mode == LIST]) r = FETCH_BIG;
    else if (!late)
        r = mode == LIST ? app_fetch(w, XInternAtom(dpy, "TARGETS", False), 65536 * sizeof(Atom), CurrentTime, &f)
                         : app_fetch_text(w, LIMIT, CurrentTime, &f);
    failed[k] = r == FETCH_TIMEOUT;
    if (failed[k]) {
        why = "返事がない";
        rest[k] = late ? 0 : now_ms() + 5000;
    }
    if (f.data && mode != LIST && f.type == UTF8_STRING) {
        d = f.data;
        n = f.len;
        f.data = NULL;
    } else if (f.data && mode == LIST && f.type == XA_ATOM && f.format == 32) {
        FILE *m = open_memstream(&d, &n);
        const int count = r == FETCH_BIG ? 0 : f.len / sizeof(Atom);
        for (int at = 0; m && at < count && r != FETCH_BIG; at += 64) {  /* まとめて聞く。1 つずつだと、多いときに待たせる */
            char *name[64] = {0};
            const int k = count - at < 64 ? count - at : 64;
            trap_errors();
            if (!XGetAtomNames(dpy, (Atom *)f.data + at, k, name))  /* 正しくないものが混ざると、途中までになることがある */
                for (int i = 0; i < k; i++) if (!name[i]) name[i] = XGetAtomName(dpy, ((Atom *)f.data)[at + i]);
            untrap_errors();
            for (int i = 0; i < k; i++) {
                if (name[i]) fprintf(m, "%s\n", name[i]);
                if (name[i]) XFree(name[i]);
            }
            if (ftell(m) > LIMIT) r = FETCH_BIG;  /* 長い名前が続くと、受け取った大きさよりずっと大きくなる */
        }
        if (m) fclose(m);
        if (r == FETCH_BIG) {
            free(d);
            d = NULL;
            n = 0;
        }
    }
    if (r == FETCH_BIG && now_ms() >= big[mode == LIST]) big[mode == LIST] = now_ms() + 5000;
    if (r == FETCH_BIG) why = "大きすぎて表示できない";
    free(f.data);
    if (!force && !d == !data && n == len && (d ? !memcmp(d, data, n) : why == note)) {
        free(d);
        return false;
    }
    free(data);
    data = d;
    len = n;
    note = why;
    bar.pos = 0;
    layout();
    return true;
}

static Window self;

/* 返事を待つ間も描き直す。閉じる求めか Esc が来ていれば、待つのをやめて、いつもの処理に渡す */
static bool meanwhile(void)
{
    XEvent e;
    while (XCheckTypedWindowEvent(dpy, self, Expose, &e))
        if (!e.xexpose.count) draw(self);
    if (XCheckTypedWindowEvent(dpy, self, ClientMessage, &e)) {
        XPutBackEvent(dpy, &e);
        if (app_closed(&e)) return false;
    }
    if (XCheckTypedWindowEvent(dpy, self, KeyPress, &e)) {
        XPutBackEvent(dpy, &e);
        if (XLookupKeysym(&e.xkey, 0) == XK_Escape) return false;
    }
    return true;
}

int clipboard_main(void)
{
    Window w = app_window("clipboard", "クリップボード", cw, ch, APP_NORMAL);
    app_resizable(w, 250, 110);
    self = w;
    app_meanwhile = meanwhile;
    XMapWindow(dpy, w);
    layout();
    long long next = 0;  /* 次に中身を調べる時刻 */
    for (;;) {
        XEvent e;
        int wait = scroll_wait(&bar);
        long long rest = next - now_ms();
        if (rest <= 0) {  /* 中身が変わったかどうかを、1 秒ごとに調べる */
            if (check(w, false)) draw(w);
            next = now_ms() + 1000;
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
                note = "受け取っている";
                layout();
                draw(w);
                check(w, true);
            }
            layout();
            draw(w);
        }
    }
    XCloseDisplay(dpy);
    return 0;
}
