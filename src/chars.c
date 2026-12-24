/* 文字選択 */
#include "sxw.h"
#include <X11/keysym.h>
#include <iconv.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CW 394
#define CH 199
#define ROWS 6
#define COLS 16
#define FIELD_W 368
#define FIELD_LINES 3

static const Rect send_button = {334, 179, 42, 18}, grid = {64, 12, 18 * COLS, 18 * ROWS};
static Scroll bar = {.r = {358, 10, SCROLL_W, 111}, .page = ROWS};

static int row[600];             /* 並べる行の先頭の文字コード (シフト JIS) */
static char (*cell)[COLS][4];    /* その行の文字 (UTF-8)。ない文字は空 */
static char typed[1024];
static bool sending;
static int chosen_row = -1, chosen_col;

static bool convert(iconv_t cd, int code, char *out)
{
    char in[2] = {code >> 8, code}, *p = code > 255 ? in : in + 1, *q = out;
    size_t ni = code > 255 ? 2 : 1, no = 3;
    memset(out, 0, 4);
    iconv(cd, NULL, NULL, NULL, NULL);
    if (iconv(cd, &p, &ni, &q, &no) == (size_t)-1 || ni) {
        memset(out, 0, 4);
        return false;
    }
    return true;
}

static void load(void)
{
    iconv_t cd = iconv_open("UTF-8", "SHIFT_JIS");
    cell = calloc(sizeof row / sizeof *row, sizeof *cell);
    if (!cell || cd == (iconv_t)-1) {
        fprintf(stderr, "s-x-window: 文字コードの表を作れない\n");
        exit(1);
    }
    for (int code = 0x20; code < 0xf000 && bar.total < (int)(sizeof row / sizeof *row); code += COLS) {
        if (code == 0x100) code = 0x8100;
        if (code == 0xa000) code = 0xe000;
        bool any = false;
        for (int i = 0; i < COLS; i++) {
            char *c = cell[bar.total][i];
            if (code + i == 0x7f || (code > 255 && ((code + i) & 255) < 0x40) || !convert(cd, code + i, c)) *c = 0;
            else any = true;
        }
        if (any) row[bar.total++] = code;
    }
    iconv_close(cd);
}

static void field(Canvas *v)
{
    app_groove(v, 8, 130, 386, 172);
    fill(v, 12, 133, 381, 168, W);
    const char *end = typed + strlen(typed), *line[sizeof typed + 1];
    int n = 0;
    line[0] = typed;
    for (const char *p = typed; p < end;) {
        p = app_wrap(p, end, FIELD_W - 4);
        line[++n] = p;
    }
    if (!n) line[n = 1] = typed;
    int first = n > FIELD_LINES ? n - FIELD_LINES : 0;
    for (int i = first; i < n; i++) app_line(v, 13, 133 + 12 * (i - first), line[i], line[i + 1], K);
    char tail[sizeof typed];
    snprintf(tail, sizeof tail, "%s", line[n - 1]);
    int x = 12 + text_width(tail), y = 133 + 12 * (n - 1 - first);
    fill(v, x, y, x + 2, y + 11, K);
}

static void draw(Window w)
{
    Canvas v = canvas_new(CW, CH, L);
    fill(&v, 2, 0, CW - 1, 0, D);
    fill(&v, 12, 5, 381, 126, W);
    fill(&v, 12, 5, 380, 125, K);
    fill(&v, 13, 6, 380, 125, L);
    fill(&v, 25, 10, 60, 121, W);  /* 文字コードの欄 */
    fill(&v, 25, 10, 58, 120, K);
    fill(&v, 26, 11, 59, 119, W);
    fill(&v, 59, 11, 59, 120, L);
    fill(&v, 26, 120, 59, 120, L);
    fill(&v, 62, 10, 353, 121, K);  /* 文字の表 */
    fill(&v, 62, 121, 352, 121, W);
    fill(&v, 63, 11, 352, 120, D);
    for (int r = 0; r < ROWS; r++) {
        char s[8];
        int at = bar.pos + r;
        snprintf(s, sizeof s, "%04X", row[at]);
        text(&v, 31, 15 + 18 * r, 24, s, K);
        for (int c = 0; c < COLS; c++) {
            int x = grid.x + 18 * c, y = grid.y + 18 * r;
            const char *t = cell[at][c];
            bool on = at == chosen_row && c == chosen_col;
            fill(&v, x + 1, y + 1, x + 17, y + 17, K);
            fill(&v, x, y, x + 16, y + 16, W);
            fill(&v, x + 1, y + 1, x + 16, y + 16, on ? K : L);
            dot(&v, x + 17, y, D);
            dot(&v, x, y + 17, D);
            if (*t) text(&v, x + 1 + (16 - text_width(t)) / 2, y + 3, 16, t, on ? W : K);
            else
                for (int j = 0; j < 16; j++)
                    for (int i = 0; i < 16; i++)
                        if (!((i + j) & 1)) dot(&v, x + 1 + i, y + 1 + j, D);
        }
    }
    scroll_draw(&v, &bar);
    field(&v);
    app_button(&v, &send_button, "送信", sending);
    blit(&v, w, 0, 0, 0);
    canvas_free(&v);
}

static void add(const char *s)
{
    size_t n = strlen(typed);
    if (n + strlen(s) < sizeof typed) strcpy(typed + n, s);
    else XBell(dpy, 0);  /* もう入らない */
}

static void rub(void)
{
    size_t n = strlen(typed);
    while (n && (typed[n - 1] & 0xc0) == 0x80) n--;
    if (n) typed[n - 1] = 0;
}

/* 選んである文字を動かし、見える位置までスクロールする */
static void move_to(int r, int c)
{
    if (chosen_row < 0) r = bar.pos, c = 0;
    chosen_row = r < 0 ? 0 : r >= bar.total ? bar.total - 1 : r;
    chosen_col = c < 0 ? 0 : c >= COLS ? COLS - 1 : c;
    if (chosen_row < bar.pos) scroll_to(&bar, chosen_row);
    if (chosen_row >= bar.pos + ROWS) scroll_to(&bar, chosen_row - ROWS + 1);
}

int chars_main(void)
{
    load();
    for (int i = 0; i < bar.total; i++)
        if (row[i] == 0x8140) bar.pos = i;  /* 全角の記号から始める */
    Window w = app_window("chars", "文字選択", CW, CH, APP_NORMAL);
    XMapWindow(dpy, w);
    for (;;) {
        XEvent e;
        bool got = app_event(&e, scroll_wait(&bar));
        if (scroll_repeat(&bar)) draw(w);
        if (!got) continue;
        if (app_closed(&e)) break;
        if (app_clipboard(&e)) continue;
        if (scroll_event(&bar, &e)) {
            draw(w);
            continue;
        }
        if (e.type == Expose && !e.xexpose.count) draw(w);
        if (e.type == KeyPress) {
            char s[16];
            KeySym k;
            int n = app_key(&e, s, sizeof s, &k);
            int r = chosen_row, c = chosen_col;
            if (k == XK_Escape) break;
            if (k == XK_Return || k == XK_KP_Enter) app_copy(w, typed, app_time(&e));
            else if (k == XK_BackSpace) rub();
            else if (k == XK_Up) move_to(r - 1, c);
            else if (k == XK_Down) move_to(r + 1, c);
            else if (k == XK_Left) move_to(r, c - 1);
            else if (k == XK_Right) move_to(r, c + 1);
            else if (k == XK_Page_Up) move_to(r - ROWS, c);
            else if (k == XK_Page_Down) move_to(r + ROWS, c);
            else if (k == XK_space && r >= 0) {
                if (r >= bar.pos && r < bar.pos + ROWS) add(cell[r][c]);
                else move_to(r, c);  /* 見えていないものは、入れずに見えるところへ戻す */
            }
            else if (e.xkey.state & ControlMask) {
                if (k == XK_c) app_copy(w, typed, app_time(&e));
            } else if (n == 1 && *s >= ' ' && *s < 0x7f) add(s);
            else continue;
            draw(w);
        }
        if (e.type == ButtonPress && e.xbutton.button == Button1) {
            if (app_in(&send_button, e.xbutton.x, e.xbutton.y)) sending = true;
            else if (app_in(&grid, e.xbutton.x, e.xbutton.y)) {
                chosen_row = bar.pos + (e.xbutton.y / scale - grid.y) / 18;
                chosen_col = (e.xbutton.x / scale - grid.x) / 18;
                add(cell[chosen_row][chosen_col]);
            }
            draw(w);
        }
        if (e.type == ButtonRelease && e.xbutton.button == Button1 && sending) {
            sending = false;
            if (app_in(&send_button, e.xbutton.x, e.xbutton.y)) app_copy(w, typed, e.xbutton.time);
            draw(w);
        }
    }
    XCloseDisplay(dpy);
    return 0;
}
