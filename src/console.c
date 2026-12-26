/* コンソール。シェルを動かす端末 (VT100 と xterm のよく使われる部分) */
#define _GNU_SOURCE
#include "sxw.h"
#include <X11/keysym.h>
#include <errno.h>
#include <fcntl.h>
#include <locale.h>
#include <poll.h>
#include <pty.h>
#include <pwd.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/signalfd.h>
#include <sys/wait.h>
#include <unistd.h>
#include <wchar.h>

#define FW 6            /* 1 文字の大きさ */
#define FH 14
#define MARGIN 4
#define HISTORY 2000    /* さかのぼれる行の数 */
#define MAXCOL 500
#define MAXROW 300

enum { BOLD = 1, DIM = 2, UNDER = 4, REVERSE = 8, HIDDEN = 16, WIDE = 32, TAIL = 64 };  /* TAIL: 全角の右半分 */
enum { DEFAULT = 16 };  /* 色の番号。0 から 15 は端末の 16 色 */
typedef struct { uint32_t ch; uint8_t fg, bg, attr; } Cell;
typedef struct { Cell *c; int n; bool wrapped, gap; int end; } Line;   /* wrapped: end 桁で折り返して、次の行に続く。gap: 全角が入らずに、右端が空いた */
typedef struct { int x, y; Cell pen; bool graphic[2], shift, origin; } Saved;

static Window win;
static int cw, ch, cols = 80, rows = 24;
static Line *grid, *other;   /* 表示している画面と、もう一方の画面 */
static bool alt;
static Line past[HISTORY];     /* 上に流れた行。輪にして使う */
static int npast, first;
static long base;              /* 画面の一番上の行の通し番号 */
static int cx, cy, top, bottom;
static bool pending;           /* 右端に書いた後。次の文字で折り返す */
static Cell pen = {' ', DEFAULT, DEFAULT, 0};
static Saved saved[2];
static bool graphic[2], shift_out;       /* 罫線の文字集合 */
static bool origin, autowrap = true, insert, newline, show = true, app_cursor, bracketed;
static int mouse;              /* 0、1000、1002、1003 */
static bool mouse_sgr;
static bool tab[MAXCOL];
static uint32_t last_char;

static int fd = -1;
static pid_t child;
static char *out;              /* 端末に渡す文字 */
static size_t nout, cap_out;
static Scroll bar;
static bool follow = true;     /* 一番下を表示している */
static struct { long line; int col; } sel_a, sel_b;
static bool selected, focused;

/* ---- 行 ---- */

static void blank(Cell *c, int n)
{
    for (int i = 0; i < n; i++) c[i] = (Cell){' ', DEFAULT, pen.bg, 0};
}

static Line new_line(int n)
{
    Line l = {malloc(n * sizeof(Cell)), n, false, false, 0};
    if (!l.c) {
        perror("s-x-window");
        exit(1);
    }
    blank(l.c, n);
    return l;
}

/* 幅を縮めて、画面の右に隠れているものを消す */
static void drop_hidden(Line *l)
{
    if (l->n <= cols) return;
    for (int i = l->c[cols].attr & TAIL ? cols - 1 : cols; i < l->n; i++) l->c[i] = (Cell){' ', DEFAULT, DEFAULT, 0};
}

static Line *line_at(long n)
{
    if (n >= base) return n - base < rows ? &grid[n - base] : NULL;
    long i = n - (base - npast);
    return i < 0 ? NULL : &past[(first + i) % HISTORY];
}

static void erase(int y, int from, int to)  /* to は含まない */
{
    Line *l = &grid[y];
    if (from < 0) from = 0;
    if (to > cols) to = cols;
    if (from >= to) return;
    /* 全角の片方だけが残らないようにする */
    if (l->c[from].attr & TAIL && from) blank(&l->c[from - 1], 1);
    if (to < cols && l->c[to].attr & TAIL) blank(&l->c[to], 1);
    if (to == cols) to = l->n;  /* 幅を縮めて、画面の右に隠れているものも消す */
    blank(l->c + from, to - from);
    if (to == l->n) l->wrapped = false;
}

static void remember(Line l)
{
    if (npast == HISTORY) {
        free(past[first].c);
        past[first] = l;
        first = (first + 1) % HISTORY;
    } else past[(first + npast++) % HISTORY] = l;
    base++;
}

static void scroll_up(int from, int n)
{
    if (n > bottom - from + 1) n = bottom - from + 1;
    for (; n > 0; n--) {
        Line l = grid[from];
        memmove(&grid[from], &grid[from + 1], (bottom - from) * sizeof *grid);
        if (!alt && !from && !top) {
            remember(l);
            l = new_line(cols);
        } else {
            blank(l.c, l.n);
            l.wrapped = false;
        }
        grid[bottom] = l;
    }
}

static void scroll_down(int from, int n)
{
    if (n > bottom - from + 1) n = bottom - from + 1;
    for (; n > 0; n--) {
        Line l = grid[bottom];
        memmove(&grid[from + 1], &grid[from], (bottom - from) * sizeof *grid);
        blank(l.c, l.n);
        l.wrapped = false;
        grid[from] = l;
    }
}

static void line_feed(void)
{
    if (cy == bottom) scroll_up(top, 1);
    else if (cy < rows - 1) cy++;
}

/* 幅を n まで広げる。縮めるときは、また広げたときに見えるように、右側を残しておく。l->n は cols より大きいことがある */
static void fit_line(Line *l, int n)
{
    if (l->n >= n) return;
    Line new = new_line(n);
    for (int i = 0; i < n; i++) new.c[i] = i < l->n ? l->c[i] : (Cell){' ', DEFAULT, DEFAULT, 0};
    new.wrapped = l->wrapped;
    new.gap = l->gap;
    new.end = l->end;
    free(l->c);
    *l = new;
}

static void resize(int c, int r)
{
    if (c < 2) c = 2;
    if (r < 1) r = 1;
    if (c > MAXCOL) c = MAXCOL;
    if (r > MAXROW) r = MAXROW;
    Cell keep = pen;
    pen.bg = DEFAULT;
    for (int s = 0; s < 2; s++) {
        Line **a = s ? &other : &grid;
        bool main_screen = alt == (s == 1);
        int old = *a ? rows : 0, *y = s ? &saved[!alt].y : &cy;
        while (old > r) {  /* 下の空いている行から減らし、足りなければ上へ流す */
            if (*y < old - 1) free((*a)[old - 1].c);
            else {
                Line l = (*a)[0];
                memmove(*a, *a + 1, (old - 1) * sizeof **a);
                if (main_screen) remember(l);
                else free(l.c);
                if (*y) --*y;
            }
            old--;
        }
        Line *p = realloc(*a, r * sizeof *p);
        if (!p) exit(1);
        *a = p;
        for (int i = 0; i < old; i++) fit_line(&p[i], c);
        for (int i = old; i < r; i++) p[i] = new_line(c);
    }
    pen = keep;
    for (int i = cols; i < c; i++) tab[i] = i % 8 == 0;
    cols = c;
    rows = r;
    top = 0;
    bottom = rows - 1;
    if (cx >= cols) cx = cols - 1;
    if (cy >= rows) cy = rows - 1;
    pending = selected = false;
    struct winsize ws = {.ws_row = rows, .ws_col = cols, .ws_xpixel = cols * FW * scale, .ws_ypixel = rows * FH * scale};
    if (fd >= 0) ioctl(fd, TIOCSWINSZ, &ws);
}

/* ---- 端末への入力 ---- */

#define OUT_MAX (128u << 20)     /* 中のプログラムが読まずにいる間に、ためておく大きさ */
#define REPLY_MAX (64u << 10)  /* 端末の状態の問い合わせへの返事は、これより多くためない */

static bool receiving;         /* 中のプログラムの出力を処理している */

static void send(const char *s, size_t n)
{
    if (nout + n > OUT_MAX) return;
    if (nout + n > cap_out) {
        size_t c = (nout + n) * 2;
        char *p = realloc(out, c);
        if (!p) return;
        out = p;
        cap_out = c;
    }
    memcpy(out + nout, s, n);
    nout += n;
}

static void flush_out(void)
{
    size_t done = 0;
    if (!nout) return;
    while (done < nout) {
        ssize_t n = write(fd, out + done, nout - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        done += n;
    }
    memmove(out, out + done, nout -= done);
}

__attribute__((format(printf, 1, 2))) static void reply(const char *fmt, ...)
{
    if (receiving && nout > REPLY_MAX) return;
    char s[64];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(s, sizeof s, fmt, ap);
    va_end(ap);
    send(s, n);
}

/* ---- 文字を書く ---- */

static void put(uint32_t c)
{
    static const uint16_t lines[] = {  /* 罫線の文字集合の _ から ~ */
        ' ', 0x25c6, 0x2592, 0x2409, 0x240c, 0x240d, 0x240a, 0xb0, 0xb1, 0x2424, 0x240b, 0x2518, 0x2510, 0x250c, 0x2514, 0x253c,
        0x23ba, 0x23bb, 0x2500, 0x23bc, 0x23bd, 0x251c, 0x2524, 0x2534, 0x252c, 0x2502, 0x2264, 0x2265, 0x3c0, 0x2260, 0xa3, 0xb7};
    if (graphic[shift_out] && c >= '_' && c <= '~') c = lines[c - '_'];
    int w = c < 0x7f ? 1 : wcwidth(c);
    if (w <= 0) return;  /* 重ねて書く文字には対応しない */
    if (w > 2) w = 2;
    if (pending || (w == 2 && cx == cols - 1)) {
        if (autowrap) {
            drop_hidden(&grid[cy]);
            grid[cy].wrapped = true;
            grid[cy].gap = !pending;
            grid[cy].end = cols;
            line_feed();
            cx = 0;
        } else cx = cols - w;
        pending = false;
    }
    Line *l = &grid[cy];
    if (insert && cx + w < cols) {
        erase(cy, cols - w, cols);
        memmove(l->c + cx + w, l->c + cx, (cols - cx - w) * sizeof(Cell));
    }
    bool wrapped = l->wrapped;
    erase(cy, cx, cx + w);
    l->wrapped = wrapped && cx + w < l->end && cx + w < cols;
    l->c[cx] = pen;
    l->c[cx].ch = c;
    if (w == 2) {
        l->c[cx].attr |= WIDE;
        l->c[cx + 1] = pen;
        l->c[cx + 1].ch = ' ';
        l->c[cx + 1].attr |= TAIL;
    }
    cx += w;
    if (cx >= cols) {
        cx = cols - 1;
        pending = true;
    }
    last_char = c;
}

/* ---- 制御の並び ---- */

static int arg[32], narg;
static char prefix, middle;
static char osc[1024];
static size_t nosc;
static enum { GROUND, ESC, ESC_MIDDLE, CSI, OSC, OSC_ESC, STRING, STRING_ESC } state;

static int num(int i, int otherwise) { return i < narg && arg[i] > 0 ? arg[i] : otherwise; }

static void move_to(int x, int y)
{
    int lo = origin ? top : 0, hi = origin ? bottom : rows - 1;
    y += lo;
    cx = x < 0 ? 0 : x >= cols ? cols - 1 : x;
    cy = y < lo ? lo : y > hi ? hi : y;
    pending = false;
}

static void save_cursor(void)
{
    saved[alt] = (Saved){cx, cy, pen, {graphic[0], graphic[1]}, shift_out, origin};
}

static void restore_cursor(void)
{
    const Saved *s = &saved[alt];
    pen = s->pen;
    if (!pen.ch) pen = (Cell){' ', DEFAULT, DEFAULT, 0};
    memcpy(graphic, s->graphic, sizeof graphic);
    shift_out = s->shift;
    origin = s->origin;
    cx = s->x < cols ? s->x : cols - 1;
    cy = s->y < rows ? s->y : rows - 1;
    pending = false;
}

static void switch_screen(bool to)
{
    if (to == alt) return;
    Line *t = grid;
    grid = other;
    other = t;
    alt = to;
    follow = true;
}

static void clear_screen(void)
{
    for (int y = 0; y < rows; y++) erase(y, 0, cols);
}

static void reset(void)
{
    switch_screen(false);
    pen = (Cell){' ', DEFAULT, DEFAULT, 0};
    clear_screen();
    memset(saved, 0, sizeof saved);
    memset(graphic, 0, sizeof graphic);
    shift_out = origin = insert = newline = app_cursor = bracketed = mouse_sgr = pending = false;
    autowrap = show = true;
    mouse = cx = cy = top = 0;
    bottom = rows - 1;
    for (int i = 0; i < MAXCOL; i++) tab[i] = i % 8 == 0;
}

static void mode(int m, bool on)
{
    if (prefix != '?') {
        if (m == 4) insert = on;
        if (m == 20) newline = on;
        return;
    }
    switch (m) {
    case 1: app_cursor = on; break;
    case 6: origin = on; move_to(0, 0); break;
    case 7: autowrap = on; break;
    case 25: show = on; break;
    case 1000: case 1002: case 1003: mouse = on ? m : 0; break;
    case 1006: mouse_sgr = on; break;
    case 47: case 1047:
        if (!on && alt) clear_screen();
        switch_screen(on);
        break;
    case 1048:
        if (on) save_cursor();
        else restore_cursor();
        break;
    case 1049:
        if (on && !alt) {
            save_cursor();
            switch_screen(true);
            clear_screen();
        } else if (!on && alt) {
            switch_screen(false);
            restore_cursor();
        }
        break;
    case 2004: bracketed = on; break;
    }
}

/* RGB を 16 色のどれかに近づける。表示に使うのは 5 色なので、おおよそでよい */
static int near_color(int r, int g, int b)
{
    int hi = r > g ? r : g, lo = r < g ? r : g;
    if (b > hi) hi = b;
    if (b < lo) lo = b;
    if (hi < 64) return 0;
    if (hi - lo < 48) return hi > 170 ? 7 : hi > 90 ? 8 : 0;
    int m = (hi + lo) / 2;
    return (r > m) | (g > m) << 1 | (b > m) << 2;
}

static int color256(int n)
{
    if (n < 0 || n > 255) return DEFAULT;
    if (n < 16) return n;
    if (n >= 232) return near_color(8 + 10 * (n - 232), 8 + 10 * (n - 232), 8 + 10 * (n - 232));
    n -= 16;
    int v[3] = {n / 36, n / 6 % 6, n % 6};
    for (int i = 0; i < 3; i++) v[i] = v[i] ? 55 + 40 * v[i] : 0;
    return near_color(v[0], v[1], v[2]);
}

static void graphics(void)
{
    if (!narg) narg = 1, arg[0] = 0;
    for (int i = 0; i < narg; i++) {
        int a = arg[i] < 0 ? 0 : arg[i];
        if (a == 0) pen = (Cell){' ', DEFAULT, DEFAULT, 0};
        else if (a == 1) pen.attr |= BOLD;
        else if (a == 2) pen.attr |= DIM;
        else if (a == 4) pen.attr |= UNDER;
        else if (a == 7) pen.attr |= REVERSE;
        else if (a == 8) pen.attr |= HIDDEN;
        else if (a == 22) pen.attr &= ~(BOLD | DIM);
        else if (a == 24) pen.attr &= ~UNDER;
        else if (a == 27) pen.attr &= ~REVERSE;
        else if (a == 28) pen.attr &= ~HIDDEN;
        else if (a >= 30 && a <= 37) pen.fg = a - 30;
        else if (a >= 40 && a <= 47) pen.bg = a - 40;
        else if (a >= 90 && a <= 97) pen.fg = a - 82;
        else if (a >= 100 && a <= 107) pen.bg = a - 92;
        else if (a == 39) pen.fg = DEFAULT;
        else if (a == 49) pen.bg = DEFAULT;
        else if (a == 38 || a == 48) {
            int c = DEFAULT;
            if (i + 2 < narg && arg[i + 1] == 5) {
                c = color256(arg[i + 2]);
                i += 2;
            } else if (i + 4 < narg && arg[i + 1] == 2) {
                c = near_color(arg[i + 2], arg[i + 3], arg[i + 4]);
                i += 4;
            } else break;
            if (a == 38) pen.fg = c;
            else pen.bg = c;
        }
    }
}

static void csi(char c)
{
    int n = num(0, 1);
    if (n > 65535) n = 65535;
    if (middle) {
        if (middle == '!' && c == 'p') {  /* 設定だけを元に戻す */
            insert = origin = app_cursor = false;
            autowrap = show = true;
            top = 0;
            bottom = rows - 1;
            pen = (Cell){' ', DEFAULT, DEFAULT, 0};
        }
        return;
    }
    if (prefix && c != 'h' && c != 'l' && c != 'c' && c != 'J' && c != 'K') return;
    switch (c) {
    case '@': case 'P': {
        Line *l = &grid[cy];
        drop_hidden(l);
        if (n > cols - cx) n = cols - cx;
        int rest = cols - cx - n;
        if (l->c[cx].attr & TAIL) erase(cy, cx, cx + 1);
        if (c == '@') {
            if (rest && l->c[cx + rest].attr & TAIL) erase(cy, cx + rest, cols);
            memmove(l->c + cx + n, l->c + cx, rest * sizeof(Cell));
            blank(l->c + cx, n);
        } else {
            if (rest && l->c[cx + n].attr & TAIL) erase(cy, cx, cx + n);
            memmove(l->c + cx, l->c + cx + n, rest * sizeof(Cell));
            blank(l->c + cx + rest, n);
        }
        l->wrapped = pending = false;
        break;
    }
    case 'A': cy = cy >= top && cy - n < top ? top : cy - n < 0 ? 0 : cy - n; pending = false; break;
    case 'B': case 'e': cy = cy <= bottom && cy + n > bottom ? bottom : cy + n >= rows ? rows - 1 : cy + n; pending = false; break;
    case 'C': case 'a': cx = cx + n >= cols ? cols - 1 : cx + n; pending = false; break;
    case 'D': cx = cx - n < 0 ? 0 : cx - n; pending = false; break;
    case 'E': cx = 0; csi('B'); break;
    case 'F': cx = 0; csi('A'); break;
    case 'G': case '`': cx = n > cols ? cols - 1 : n - 1; pending = false; break;
    case 'd': move_to(cx, n - 1); break;
    case 'H': case 'f': move_to((num(1, 1) > cols ? cols : num(1, 1)) - 1, (n > rows ? rows : n) - 1); break;
    case 'I':
        while (n-- && cx < cols - 1) do cx++; while (cx < cols - 1 && !tab[cx]);
        break;
    case 'Z':
        while (n-- && cx) do cx--; while (cx && !tab[cx]);
        pending = false;
        break;
    case 'J': {
        int a = num(0, 0);
        if (a == 3) {
            for (int i = 0; i < npast; i++) free(past[(first + i) % HISTORY].c);
            npast = first = 0;
            break;
        }
        if (a == 0) erase(cy, cx, cols);
        if (a == 1) erase(cy, 0, cx + 1);
        for (int y = a == 0 ? cy + 1 : 0; y < (a == 1 ? cy : rows); y++) erase(y, 0, cols);
        pending = false;
        break;
    }
    case 'K': {
        int a = num(0, 0);
        erase(cy, a == 0 ? cx : 0, a == 1 ? cx + 1 : cols);
        pending = false;
        break;
    }
    case 'L': case 'M':
        if (cy < top || cy > bottom) break;
        if (c == 'L') scroll_down(cy, n);
        else {
            bool a = alt;  /* 消す行を履歴に入れない */
            alt = true;
            scroll_up(cy, n);
            alt = a;
        }
        cx = 0;
        pending = false;
        break;
    case 'S': scroll_up(top, n); break;
    case 'T': if (narg <= 1) scroll_down(top, n); break;
    case 'X': erase(cy, cx, cx + (n > cols ? cols : n)); pending = false; break;
    case 'b':
        if (last_char) for (int i = 0; i < n && i < cols * rows; i++) put(last_char);
        break;
    case 'c':
        if (num(0, 0)) break;
        if (prefix == '>') reply("\033[>0;0;0c");
        else if (!prefix) reply("\033[?6c");
        break;
    case 'g':
        if (num(0, 0) == 3) memset(tab, 0, sizeof tab);
        else if (!num(0, 0)) tab[cx] = false;
        break;
    case 'h': case 'l':
        for (int i = 0; i < narg; i++) mode(arg[i], c == 'h');
        break;
    case 'm': graphics(); break;
    case 'n':
        if (n == 5) reply("\033[0n");
        if (n == 6) reply("\033[%d;%dR", cy + 1 - (origin ? top : 0), cx + 1);
        break;
    case 'r': {
        int a = num(0, 1) - 1, b = num(1, rows) - 1;
        if (b >= rows) b = rows - 1;
        if (a >= b) break;
        top = a;
        bottom = b;
        move_to(0, 0);
        break;
    }
    case 's': save_cursor(); break;
    case 'u': restore_cursor(); break;
    }
}

static void escape(char c)
{
    state = GROUND;
    switch (c) {
    case '[':
        state = CSI;
        narg = 0;
        prefix = middle = 0;
        break;
    case ']': state = OSC; nosc = 0; break;
    case 'P': case 'X': case '^': case '_': state = STRING; break;
    case '(': case ')': case '*': case '+': case '#': case '%': case ' ':
        state = ESC_MIDDLE;
        middle = c;
        break;
    case '7': save_cursor(); break;
    case '8': restore_cursor(); break;
    case 'D': line_feed(); break;
    case 'E': line_feed(); cx = 0; pending = false; break;
    case 'H': tab[cx] = true; break;
    case 'M':
        if (cy == top) scroll_down(top, 1);
        else if (cy) cy--;
        pending = false;
        break;
    case 'c': reset(); break;
    }
}

static void title(void)
{
    osc[nosc] = 0;
    if ((osc[0] != '0' && osc[0] != '2') || osc[1] != ';') return;
    /* 途中で切れた文字があれば捨てる */
    size_t n = nosc;
    while (n > 2 && (osc[n - 1] & 0xc0) == 0x80) n--;
    if (n > 2 && (unsigned char)osc[n - 1] >= 0xc0) {
        unsigned char lead = osc[n - 1];
        size_t want = lead >= 0xf0 ? 4 : lead >= 0xe0 ? 3 : 2;
        if (nosc - (n - 1) != want) osc[n - 1] = 0;
    }
    app_title(win, osc[2] ? osc + 2 : "コンソール");
}

static void control(unsigned char c)
{
    switch (c) {
    case 7: XBell(dpy, 0); break;
    case 8: if (cx && !pending) cx--; pending = false; break;
    case 9:
        while (cx < cols - 1) if (tab[++cx]) break;
        break;
    case 10: case 11: case 12:
        line_feed();
        if (newline) cx = 0;
        pending = false;
        break;
    case 13: cx = 0; pending = false; break;
    case 14: shift_out = true; break;
    case 15: shift_out = false; break;
    }
}

static void feed(unsigned char c)
{
    static uint32_t u;
    static int left;
    static uint32_t least;
    switch (state) {
    case OSC_ESC: case STRING_ESC:
        if (state == OSC_ESC) title();
        state = GROUND;
        if (c != '\\') escape(c);
        return;
    case OSC:
        if (c == 7) title(), state = GROUND;
        else if (c == 27) state = OSC_ESC;
        else if (c == 24 || c == 26) state = GROUND;
        else if (c >= 32 && nosc < sizeof osc - 1) osc[nosc++] = c;
        return;
    case STRING:
        if (c == 27) state = STRING_ESC;
        else if (c == 24 || c == 26) state = GROUND;
        return;
    default: break;
    }
    if (c == 27) {
        state = ESC;
        left = 0;
        return;
    }
    if (c < 32) {
        if (c == 24 || c == 26) state = GROUND;
        else control(c);
        left = 0;
        return;
    }
    switch (state) {
    case ESC: escape(c); return;
    case ESC_MIDDLE:
        state = GROUND;
        if (middle == '(') graphic[0] = c == '0';
        if (middle == ')') graphic[1] = c == '0';
        if (middle == '#' && c == '8')
            for (int y = 0; y < rows; y++) {
                drop_hidden(&grid[y]);
                for (int x = 0; x < cols; x++) grid[y].c[x] = (Cell){'E', DEFAULT, DEFAULT, 0};
            }
        return;
    case CSI:
        if (c >= '0' && c <= '9') {
            if (!narg) arg[narg++] = -1;
            int *a = &arg[narg - 1];
            if (*a < 0) *a = 0;
            if (*a < 100000) *a = *a * 10 + c - '0';
        } else if (c == ';' || c == ':') {
            if (!narg) arg[narg++] = -1;
            if (narg < (int)(sizeof arg / sizeof *arg)) arg[narg++] = -1;
        } else if (c >= '<' && c <= '?') prefix = c;
        else if (c < '0') middle = c;
        else if (c >= '@' && c < 0x7f) {
            state = GROUND;
            csi(c);
        }
        return;
    default: break;
    }
    if (c == 0x7f) return;
    if (c < 0x80) {
        if (left) put(0xfffd);
        left = 0;
        put(c);
    } else if (c < 0xc0) {
        if (!left) {
            put(0xfffd);
            return;
        }
        u = u << 6 | (c & 0x3f);
        if (!--left) put(u < least || u > 0x10ffff || (u >= 0xd800 && u < 0xe000) ? 0xfffd : u);
    } else {
        if (left) put(0xfffd);
        left = c >= 0xf8 ? 0 : c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : 1;
        least = left == 3 ? 0x10000 : left == 2 ? 0x800 : 0x80;
        u = c & (0x3f >> left);
        if (!left) put(0xfffd);
    }
}

/* ---- 表示 ---- */

static size_t utf8(uint32_t u, char *s)
{
    if (u < 0x80) return s[0] = u, 1;
    if (u < 0x800) return s[0] = 0xc0 | u >> 6, s[1] = 0x80 | (u & 0x3f), 2;
    if (u < 0x10000) return s[0] = 0xe0 | u >> 12, s[1] = 0x80 | (u >> 6 & 0x3f), s[2] = 0x80 | (u & 0x3f), 3;
    s[0] = 0xf0 | u >> 18;
    s[1] = 0x80 | (u >> 12 & 0x3f);
    s[2] = 0x80 | (u >> 6 & 0x3f);
    s[3] = 0x80 | (u & 0x3f);
    return 4;
}

/* 罫線は、隣の文字とつながるように自分で描く。描いたら true */
static bool ruled(Canvas *v, int x, int y, uint32_t u, enum color c)
{
    enum { UP = 1, DOWN = 2, LEFT = 4, RIGHT = 8 };
    static const struct { uint16_t u; uint8_t arm; } t[] = {
        {0x2500, 12}, {0x2502, 3}, {0x250c, 10}, {0x2510, 6}, {0x2514, 9}, {0x2518, 5}, {0x251c, 11}, {0x2524, 7},
        {0x252c, 14}, {0x2534, 13}, {0x253c, 15}, {0x256d, 10}, {0x256e, 6}, {0x256f, 5}, {0x2570, 9}, {0x2574, 4},
        {0x2575, 1}, {0x2576, 8}, {0x2577, 2}, {0x2501, 12}, {0x2503, 3}, {0x250f, 10}, {0x2513, 6}, {0x2517, 9},
        {0x251b, 5}, {0x2523, 11}, {0x252b, 7}, {0x2533, 14}, {0x253b, 13}, {0x254b, 15}, {0x2550, 12}, {0x2551, 3},
        {0x2554, 10}, {0x2557, 6}, {0x255a, 9}, {0x255d, 5}, {0x2560, 11}, {0x2563, 7}, {0x2566, 14}, {0x2569, 13},
        {0x256c, 15}};
    /* 四分割のブロック。左上 1、右上 2、左下 4、右下 8 */
    static const uint8_t quadrant[] = {4, 8, 1, 13, 9, 7, 11, 2, 6, 14};
    int mx = x + 2, my = y + 6;
    for (size_t i = 0; i < sizeof t / sizeof *t; i++)
        if (t[i].u == u) {
            if (t[i].arm & UP) fill(v, mx, y, mx, my, c);
            if (t[i].arm & DOWN) fill(v, mx, my, mx, y + FH - 1, c);
            if (t[i].arm & LEFT) fill(v, x, my, mx, my, c);
            if (t[i].arm & RIGHT) fill(v, mx, my, x + FW - 1, my, c);
            return true;
        }
    if (u == 0x2580) fill(v, x, y, x + FW - 1, y + FH / 2 - 1, c);
    else if (u >= 0x2581 && u <= 0x2588) fill(v, x, y + FH - FH * (int)(u - 0x2580) / 8, x + FW - 1, y + FH - 1, c);
    else if (u >= 0x2589 && u <= 0x258f) fill(v, x, y, x + (FW * (int)(0x2590 - u) + 7) / 8 - 1, y + FH - 1, c);
    else if (u == 0x2590) fill(v, x + FW / 2, y, x + FW - 1, y + FH - 1, c);
    else if (u >= 0x2591 && u <= 0x2593) {
        for (int j = 0; j < FH; j++)
            for (int i = 0; i < FW; i++)
                if (u == 0x2592 ? (i + j) % 2 : ((i + 2 * j) % 4 == 0) == (u == 0x2591)) dot(v, x + i, y + j, c);
    } else if (u == 0x2594) fill(v, x, y, x + FW - 1, y + FH / 8 - 1, c);
    else if (u == 0x2595) fill(v, x + FW - 1, y, x + FW - 1, y + FH - 1, c);
    else if (u >= 0x2596 && u <= 0x259f) {
        for (int i = 0; i < 4; i++) {
            int qx = x + i % 2 * (FW / 2), qy = y + i / 2 * (FH / 2);
            if (quadrant[u - 0x2596] >> i & 1) fill(v, qx, qy, qx + FW / 2 - 1, qy + FH / 2 - 1, c);
        }
    } else if ((u >= 0x2504 && u <= 0x250b) || (u >= 0x254c && u <= 0x254f)) {  /* 破線。1 文字を 2～4 つに切る */
        bool down = u >= 0x254c ? u >= 0x254e : (u - 0x2504) % 4 >= 2;
        int len = down ? FH : FW, step = len / (u >= 0x254c ? 2 : u >= 0x2508 ? 4 : 3);
        if (step < 2) step = 2;
        for (int i = 0; i < len; i++)
            if (i % step != step - 1) dot(v, down ? mx : x + i, down ? y + i : my, c);
    } else if (u >= 0x2800 && u <= 0x28ff) {  /* 点字。点は左の列の上から 0、1、2、6、右の列が 3、4、5、7 ビット */
        static const uint8_t bit[] = {0, 3, 1, 4, 2, 5, 6, 7};
        for (int i = 0; i < 8; i++) {
            int px = x + 1 + i % 2 * 3, py = y + 1 + i / 2 * 3;
            if (u >> bit[i] & 1) fill(v, px, py, px + 1, py + 1, c);
        }
    } else return false;
    return true;
}

static void letter(Canvas *v, int x, int y, const Cell *l, enum color c)
{
    char s[5] = {0};
    if (l->ch == ' ' || ruled(v, x, y, l->ch, c)) return;
    utf8(l->ch, s);
    int w = text_width(s), room = l->attr & WIDE ? 12 : 6;
    if (w <= room) {
        text(v, x, y + 1, room, s, c);
        return;
    }
    /* フォントでは全角、端末では半角の文字。半角の絵がなければ、横を半分に縮める */
    if (text_half(v, x, y + 1, l->ch, c)) return;
    Canvas one = canvas_new(12, 12, L);
    text(&one, 0, 0, 12, s, K);
    for (int j = 0; j < 12; j++)
        for (int i = 0; i < 6; i++)
            if (one.p[j * 12 + 2 * i] == K || one.p[j * 12 + 2 * i + 1] == K) dot(v, x + i, y + 1 + j, c);
    canvas_free(&one);
}

/* 16 色を、読める 5 色の組に直す */
static void colors(const Cell *l, bool invert, enum color *fg, enum color *bg)
{
    int f = l->fg, b = l->bg;
    bool dim = l->attr & DIM || f == 8;
    *bg = b == DEFAULT ? L : b == 0 || b == 8 ? K : b == 7 || b == 15 ? W : D;
    if (*bg == K || *bg == D) *fg = f == 0 && *bg == D ? K : *bg == K && (f == 2 || f == 10) ? G : *bg == K && dim ? D : W;
    else *fg = dim ? D : K;
    if (!(l->attr & REVERSE) != !invert) {
        enum color t = *fg;
        *fg = *bg;
        *bg = t;
    }
    if (l->attr & HIDDEN) *fg = *bg;
}

static bool in_selection(long n, int col)
{
    if (!selected) return false;
    bool swap = sel_b.line < sel_a.line || (sel_b.line == sel_a.line && sel_b.col < sel_a.col);
    long l0 = swap ? sel_b.line : sel_a.line, l1 = swap ? sel_a.line : sel_b.line;
    int c0 = swap ? sel_b.col : sel_a.col, c1 = swap ? sel_a.col : sel_b.col;
    return (n > l0 || (n == l0 && col >= c0)) && (n < l1 || (n == l1 && col < c1));
}

static void redraw(void)
{
    int past_lines = alt ? 0 : npast;
    bar.r = (Rect){cw - 18, 0, SCROLL_W, ch - 2};
    bar.total = past_lines + rows;
    bar.page = rows;
    if (follow) bar.pos = past_lines;
    scroll_to(&bar, bar.pos);
    Canvas v = canvas_new(cw, ch, L);
    long from = base - past_lines + bar.pos;
    for (int r = 0; r < rows; r++) {
        const Line *l = line_at(from + r);
        if (!l) continue;
        int y = MARGIN + r * FH;
        for (int pass = 0; pass < 2; pass++)  /* 背景を先に塗り、隣にはみ出した文字を消さない */
            for (int c = 0; c < l->n && c < cols; c++) {
                const Cell *p = &l->c[c];
                enum color fg, bg;
                bool here = show && from + r == base + cy && (c == cx || (p->attr & TAIL && c == cx + 1));
                colors(p, in_selection(from + r, c) != (here && focused), &fg, &bg);
                int x = MARGIN + c * FW;
                if (!pass) fill(&v, x, y, x + FW - 1, y + FH - 1, bg);
                else {
                    if (!(p->attr & TAIL) && !(p->attr & WIDE && c == cols - 1)) letter(&v, x, y, p, fg);
                    if (p->attr & UNDER) fill(&v, x, y + FH - 1, x + FW - 1, y + FH - 1, fg);
                    if (here && !focused) fill(&v, x, y + FH - 2, x + FW - 1, y + FH - 1, fg);
                }
            }
    }
    scroll_draw(&v, &bar);
    blit(&v, win, 0, 0, 0);
    canvas_free(&v);
}

/* ---- 選択 ---- */

static void copy(Time t)
{
    char *s = NULL;
    size_t n = 0;
    FILE *f = selected ? open_memstream(&s, &n) : NULL;
    if (!f) return;
    long a = sel_a.line < sel_b.line ? sel_a.line : sel_b.line, b = sel_a.line + sel_b.line - a;
    for (long i = a; i <= b; i++) {
        const Line *l = line_at(i);
        if (!l) continue;
        /* 幅を縮めた後の、画面に出ていない右側は写さない */
        const bool wrapped = l->wrapped && l->end <= cols;
        int end = wrapped ? l->end : l->n < cols ? l->n : cols;  /* 幅を広げても、折り返した桁まで */
        if (end == cols && l->c[end - 1].attr & WIDE) end--;  /* 右半分が隠れていて、画面に出ていない */
        if (!wrapped) while (end && l->c[end - 1].ch == ' ' && !(l->c[end - 1].attr & TAIL)) end--;
        else {  /* 全角が入らずに空いた右端は、文字ではない */
            const Line *next = line_at(i + 1);
            if (l->gap && next && next->c[0].attr & WIDE && l->c[end - 1].ch == ' ' && !(l->c[end - 1].attr & TAIL)) end--;
        }
        for (int c = 0; c < end; c++) {
            char u[4];
            if (in_selection(i, c) && !(l->c[c].attr & TAIL)) fwrite(u, 1, utf8(l->c[c].ch, u), f);
        }
        if (i < b && !wrapped) fputc('\n', f);
    }
    fclose(f);
    if (n) app_copy(win, s, t);
    free(s);
}

static void paste(Time t)
{
    char *s = app_paste(win, t);
    if (!s) return;
    size_t n = 0;
    for (char *p = s; *p; p++) {  /* 改行は Return に直す。ほかの制御文字は、コマンドを実行させないように捨てる */
        if ((unsigned char)*p == 0xc2 && (unsigned char)p[1] >= 0x80 && (unsigned char)p[1] < 0xa0) p++;  /* U+0080 から U+009F */
        else if (*p == '\n') s[n++] = '\r';
        else if ((unsigned char)*p >= 32 ? *p != 0x7f : *p == '\t') s[n++] = *p;
    }
    if (bracketed) send("\033[200~", 6);
    send(s, n);
    if (bracketed) send("\033[201~", 6);
    free(s);
    follow = true;
}

static void cell_at(int px, int py, int *c, int *r)
{
    int x = px / scale - MARGIN, y = py / scale - MARGIN;
    *c = px < 0 || x < 0 ? 0 : x / FW >= cols ? cols - 1 : x / FW;
    *r = py < 0 || y < 0 ? 0 : y / FH >= rows ? rows - 1 : y / FH;
}

static void point(int px, int py, long *line, int *col)
{
    int r, x = px / scale - MARGIN;
    cell_at(px, py, col, &r);
    *col = px < 0 || x < 0 ? 0 : (x + FW / 2) / FW > cols ? cols : (x + FW / 2) / FW;
    *line = base - (alt ? 0 : npast) + bar.pos + r;
    const Line *l = line_at(*line);
    if (l && *col < l->n && l->c[*col].attr & TAIL) --*col;
}

static bool word_char(const Cell *c) { return c->ch != ' ' && !(c->ch < 128 && strchr("\"'`()[]{}<>|;,", c->ch)); }

static void select_word(int px, int py)
{
    int c, r;
    cell_at(px, py, &c, &r);
    long n = base - (alt ? 0 : npast) + bar.pos + r;
    const Line *l = line_at(n);
    if (!l || c >= l->n || !(word_char(&l->c[c]) || l->c[c].attr & TAIL)) return;
    int a = c, b = c + 1;
    while (a && (word_char(&l->c[a - 1]) || l->c[a - 1].attr & TAIL)) a--;
    while (b < l->n && (word_char(&l->c[b]) || l->c[b].attr & TAIL)) b++;
    sel_a.line = sel_b.line = n;
    sel_a.col = a;
    sel_b.col = b;
    selected = true;
}

/* アプリがマウスを使うときに、押した場所を伝える */
static void report(int button, bool up, int px, int py, unsigned int mods)
{
    int c, r;
    cell_at(px, py, &c, &r);
    int b = button | (mods & Mod1Mask ? 8 : 0) | (mods & ControlMask ? 16 : 0);
    if (mouse_sgr) reply("\033[<%d;%d;%d%c", b, c + 1, r + 1, up ? 'm' : 'M');
    else if (c < 223 && r < 223) {
        char s[6] = {27, '[', 'M', 32 + (up ? (b & ~3) | 3 : b), 33 + c, 33 + r};
        send(s, 6);
    }
}

/* ---- キー ---- */

static void page(int by)
{
    scroll_to(&bar, bar.pos + by);
    follow = bar.pos >= bar.total - bar.page;
}

static void key(const XEvent *e)
{
    static const struct { KeySym k, pad; const char *tail; int n; } keys[] = {
        {XK_Up, XK_KP_Up, "A", 0}, {XK_Down, XK_KP_Down, "B", 0}, {XK_Right, XK_KP_Right, "C", 0},
        {XK_Left, XK_KP_Left, "D", 0}, {XK_Home, XK_KP_Home, "H", 0}, {XK_End, XK_KP_End, "F", 0},
        {XK_F1, XK_KP_F1, "P", 1}, {XK_F2, XK_KP_F2, "Q", 1}, {XK_F3, XK_KP_F3, "R", 1}, {XK_F4, XK_KP_F4, "S", 1},
        {XK_Insert, XK_KP_Insert, "~", 2}, {XK_Delete, XK_KP_Delete, "~", 3}, {XK_Page_Up, XK_KP_Page_Up, "~", 5},
        {XK_Page_Down, XK_KP_Page_Down, "~", 6}, {XK_F5, 0, "~", 15}, {XK_F6, 0, "~", 17}, {XK_F7, 0, "~", 18},
        {XK_F8, 0, "~", 19}, {XK_F9, 0, "~", 20}, {XK_F10, 0, "~", 21}, {XK_F11, 0, "~", 23}, {XK_F12, 0, "~", 24}};
    char s[4096];  /* 日本語入力の確定は長いことがある */
    KeySym k;
    int n = app_key(e, s, sizeof s, &k);
    unsigned int st = e->xkey.state;
    bool shift = st & ShiftMask, ctrl = st & ControlMask, meta = st & Mod1Mask;
    KeySym plain = XLookupKeysym((XKeyEvent *)&e->xkey, 0);
    if (ctrl && shift && plain == XK_c) { copy(e->xkey.time); return; }
    if ((ctrl && shift && plain == XK_v) || (shift && !ctrl && k == XK_Insert)) { paste(e->xkey.time); return; }
    if (shift && !ctrl && (k == XK_Page_Up || k == XK_Page_Down) && !alt) {
        page(k == XK_Page_Up ? 1 - rows : rows - 1);
        return;
    }
    if (n || !IsModifierKey(k)) {
        if (k != NoSymbol || n) follow = true;
        selected = false;
    }
    int m = 1 + shift + 2 * meta + 4 * ctrl;
    for (size_t i = 0; i < sizeof keys / sizeof *keys; i++) {
        if (k != keys[i].k && (!keys[i].pad || k != keys[i].pad)) continue;
        if (keys[i].n >= 2) {
            if (m > 1) reply("\033[%d;%d~", keys[i].n, m);
            else reply("\033[%d~", keys[i].n);
        } else if (m > 1) reply("\033[1;%d%s", m, keys[i].tail);
        else reply("\033%c%s", keys[i].n || app_cursor ? 'O' : '[', keys[i].tail);
        return;
    }
    if (k == XK_ISO_Left_Tab || (k == XK_Tab && shift)) { reply("\033[Z"); return; }
    if (k == XK_BackSpace) {
        *s = ctrl ? 8 : 0x7f;
        n = 1;
    }
    if (k == XK_Return || k == XK_KP_Enter) {
        *s = '\r';
        n = 1;
        if (newline) s[n++] = '\n';
    }
    if (ctrl && plain == XK_space && !n) *s = 0, n = 1;
    if (n <= 0) return;
    if (meta) send("\033", 1);
    send(s, n);
}

static void menu(const XEvent *e)
{
    Menu m = {0};
    menu_add(&m, "コピー", selected ? ACT_WINDOW : ACT_DISABLED, NULL);
    menu_add(&m, "貼り付け", ACT_WINDOW, NULL);
    menu_add(&m, "", ACT_SEPARATOR, NULL);
    menu_add(&m, "初期化", ACT_WINDOW, NULL);
    for (int i = 0; i < m.n; i++) m.item[i].win = i;
    const MenuItem *it = app_menu(&m, e);
    int act = it ? (int)it->win : -1;
    menu_clear(&m);
    if (act == 0) copy(last_time);
    if (act == 1) paste(last_time);
    if (act == 3) reset();
}

/* ---- 起動 ---- */

static bool start(const char *command)
{
    struct winsize ws = {.ws_row = rows, .ws_col = cols, .ws_xpixel = cols * FW * scale, .ws_ypixel = rows * FH * scale};
    child = forkpty(&fd, NULL, NULL, &ws);
    if (child < 0) return false;
    if (!child) {
        const struct passwd *pw = getpwuid(getuid());
        const char *shell = getenv("SHELL"), *home = getenv("HOME");
        if (!shell || access(shell, X_OK)) shell = pw && pw->pw_shell && *pw->pw_shell ? pw->pw_shell : "/bin/sh";
        for (int s = 1; s < NSIG; s++) signal(s, SIG_DFL);
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, NULL);
        char id[32];
        snprintf(id, sizeof id, "%lu", win);
        setenv("TERM", "xterm-256color", 1);
        setenv("WINDOWID", id, 1);
        unsetenv("COLORTERM");
        unsetenv("COLUMNS");
        unsetenv("LINES");
        if (!command && home && chdir(home)) {}  /* コマンドは、画面の登録で調べたのと同じ場所で実行する */
        close_range(3, ~0U, 0);
        if (command) execl("/bin/sh", "sh", "-c", command, (char *)NULL);
        else execl(shell, shell, (char *)NULL);
        dprintf(2, "%s: %s\r\n", command ? "sh" : shell, strerror(errno));
        _exit(127);
    }
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    fcntl(fd, F_SETFL, O_NONBLOCK);
    return true;
}

/* 届いた文字を処理する。相手が終わっていれば false */
static bool receive(bool *any)
{
    static unsigned char buf[65536];
    ssize_t n = read(fd, buf, sizeof buf);
    if (n < 0 && (errno == EAGAIN || errno == EINTR)) return true;
    if (n <= 0) return false;
    *any = true;
    if (selected && (sel_a.line >= base || sel_b.line >= base)) selected = false;  /* 選んだところが書き換わる */
    long was = base;
    int kept = npast;
    receiving = true;
    for (ssize_t i = 0; i < n; i++) feed(buf[i]);
    receiving = false;
    const long lost = base - was - (npast - kept);  /* あふれて捨てた行の数。見ている行を動かさない */
    if (!follow && !alt && npast == HISTORY && lost > 0) scroll_to(&bar, bar.pos - (int)lost);
    return true;
}

/* シェルが終わっていれば true。ほかのプログラムが端末を開いたまま残っていると、read では分からない */
static bool finished(int sig)
{
    struct signalfd_siginfo si;
    while (read(sig, &si, sizeof si) == sizeof si) {}
    if (waitpid(child, NULL, WNOHANG) == 0) return false;
    for (int i = 0; i < 16; i++) {  /* 残っている出力を読む */
        bool any = false;
        if (!receive(&any) || !any) break;
    }
    return true;
}

int console_main(const char *command)
{
    sigset_t chld;
    sigemptyset(&chld);
    sigaddset(&chld, SIGCHLD);
    signal(SIGCHLD, SIG_DFL);
    sigprocmask(SIG_BLOCK, &chld, NULL);
    const int sig = signalfd(-1, &chld, SFD_CLOEXEC | SFD_NONBLOCK);
    if (!setlocale(LC_CTYPE, "") || wcwidth(0x3042) != 2) setlocale(LC_CTYPE, "C.UTF-8");
    cw = 2 * MARGIN + cols * FW + 18;
    ch = 2 * MARGIN + rows * FH;
    win = app_window("console", "コンソール", cw, ch, APP_NORMAL);
    app_resizable(win, 2 * MARGIN + 20 * FW + 18, 110);
    int r = rows, c = cols;
    rows = 0;
    resize(c, r);
    reset();
    XWindowAttributes a;
    XGetWindowAttributes(dpy, win, &a);
    XSelectInput(dpy, win, a.your_event_mask | FocusChangeMask);
    XMapWindow(dpy, win);
    app_input(win);
    if (!start(command)) {
        app_tell(win, "コンソール", strerror(errno), redraw);
        return 1;
    }
    bool dirty = false, dragging = false, done = false;
    int held = 0, seen_c = -1, seen_r = -1;
    long long drawn = 0;
    Time pressed = 0;
    while (!done) {
        long long now = now_ms();
        if (dirty && (now - drawn >= 30 || now < drawn)) {
            redraw();
            drawn = now;
            dirty = false;
        }
        XFlush(dpy);
        int wait = scroll_wait(&bar);
        if (dirty && (wait < 0 || wait > 30 - (now - drawn))) wait = 30 - (now - drawn);
        if (XPending(dpy)) wait = 0;
        struct pollfd p[3] = {{ConnectionNumber(dpy), POLLIN, 0}, {fd, POLLIN | (nout ? POLLOUT : 0), 0}, {sig, POLLIN, 0}};
        if (poll(p, 3, wait) < 0 && errno != EINTR) break;
        if (p[2].revents & POLLIN && finished(sig)) break;
        if (p[1].revents & (POLLIN | POLLHUP | POLLERR) && !receive(&dirty)) break;
        flush_out();
        if (scroll_repeat(&bar)) {
            follow = bar.pos >= bar.total - bar.page;
            dirty = true;
        }
        /* 出力が続いていても操作を受け付け、操作が続いていても出力を読む */
        for (int i = 0; i < 50 && XPending(dpy); i++) {
            XEvent e;
            if (!app_event(&e, 0) || app_clipboard(&e)) continue;
            if (app_closed(&e)) {
                done = true;
                break;
            }
            bool wheel = e.type == ButtonPress && (e.xbutton.button == Button4 || e.xbutton.button == Button5);
            const bool shift = wheel && e.xbutton.state & ShiftMask;  /* マウスを使うアプリでも、Shift を押せばさかのぼれる */
            if (!(wheel && (alt || (mouse && !shift))) && scroll_event(&bar, &e)) {
                follow = bar.pos >= bar.total - bar.page;
                dirty = true;
                continue;
            }
            unsigned int mods = e.type == MotionNotify ? e.xmotion.state : e.xbutton.state;
            switch (e.type) {
            case Expose: dirty = true; break;
            case FocusIn: case FocusOut:
                if (e.xfocus.mode == NotifyNormal || e.xfocus.mode == NotifyWhileGrabbed) focused = e.type == FocusIn;
                dirty = true;
                break;
            case ConfigureNotify: case ClientMessage: {
                XWindowAttributes a;
                XGetWindowAttributes(dpy, win, &a);
                if (a.width / scale == cw && a.height / scale == ch) break;
                cw = a.width / scale;
                ch = a.height / scale;
                resize((cw - 18 - 2 * MARGIN) / FW, (ch - 2 * MARGIN) / FH);
                dirty = true;
                break;
            }
            case KeyPress: key(&e); dirty = true; break;
            case ButtonPress:
                if (mouse && !(mods & ShiftMask) && e.xbutton.button <= Button5) {
                    int b = e.xbutton.button;
                    report(b >= 4 ? 60 + b : b - 1, false, e.xbutton.x, e.xbutton.y, mods);
                    if (b < 4) held = b;
                } else if (wheel) {  /* 画面全体を使うアプリでは、矢印キーの代わりにする */
                    for (int k = 0; k < 3; k++)
                        reply("\033%c%c", app_cursor ? 'O' : '[', e.xbutton.button == Button4 ? 'A' : 'B');
                } else if (e.xbutton.button == Button1) {
                    bool twice = (uint32_t)(e.xbutton.time - pressed) < 400;
                    pressed = e.xbutton.time;
                    if (twice) select_word(e.xbutton.x, e.xbutton.y);
                    else {
                        point(e.xbutton.x, e.xbutton.y, &sel_a.line, &sel_a.col);
                        sel_b = sel_a;
                        selected = false;
                        dragging = true;
                    }
                } else if (e.xbutton.button == Button3) menu(&e);
                dirty = true;
                break;
            case MotionNotify:
                if (held && mouse >= 1002) {
                    int c1, r1;
                    cell_at(e.xmotion.x, e.xmotion.y, &c1, &r1);
                    if (c1 != seen_c || r1 != seen_r) report(32 + held - 1, false, e.xmotion.x, e.xmotion.y, mods);
                    seen_c = c1;
                    seen_r = r1;
                } else if (dragging) {
                    if (e.xmotion.y < 0) page(-1);
                    if (e.xmotion.y >= ch * scale) page(1);
                    point(e.xmotion.x, e.xmotion.y, &sel_b.line, &sel_b.col);
                    selected = sel_a.line != sel_b.line || sel_a.col != sel_b.col;
                    dirty = true;
                }
                break;
            case ButtonRelease:
                if (held && e.xbutton.button == (unsigned)held) {
                    if (mouse) report(held - 1, true, e.xbutton.x, e.xbutton.y, mods);
                    held = 0;
                }
                if (e.xbutton.button == Button1) dragging = false;
                break;
            }
        }
        flush_out();
    }
    close(fd);  /* 動いているものには SIGHUP が届く */
    XCloseDisplay(dpy);
    return 0;
}
