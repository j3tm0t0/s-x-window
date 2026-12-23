/* 電卓。枠のないウィンドウに自分で枠を描く。寸法は docs/spec.md の「電卓」による */
#define _GNU_SOURCE  /* strtof128 など */
#include "sxw.h"
#include <X11/keysym.h>
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CW 145
#define CH 149
#define DIGITS 14   /* 10 進で入力、表示できる桁数 */

/* キー。数字と演算子は、その文字で表す */
enum { K_OFF = 'q', K_MODE = 'h', K_CLEAR = 'c', K_CE = 'e', K_SIGN = 'n', K_COPY = 'y', K_PASTE = 'p' };

static const struct key {
    char id;
    Rect r;
    bool dark;
    const char *label;  /* NULL なら id から決める */
} keys[] = {
    {K_OFF, {6, 41, 22, 16}, true, "OFF"}, {K_MODE, {31, 41, 22, 16}, true, NULL},
    {K_CLEAR, {56, 41, 20, 20}, true, NULL}, {K_CE, {76, 41, 20, 20}, true, NULL},
    {K_SIGN, {96, 41, 20, 20}, true, NULL}, {'/', {116, 41, 20, 20}, true, NULL},
    {'E', {10, 61, 20, 20}, false, NULL}, {'F', {30, 61, 20, 20}, false, NULL},
    {'7', {56, 61, 20, 20}, false, NULL}, {'8', {76, 61, 20, 20}, false, NULL}, {'9', {96, 61, 20, 20}, false, NULL},
    {'*', {116, 61, 20, 20}, true, NULL},
    {'C', {10, 81, 20, 20}, false, NULL}, {'D', {30, 81, 20, 20}, false, NULL},
    {'4', {56, 81, 20, 20}, false, NULL}, {'5', {76, 81, 20, 20}, false, NULL}, {'6', {96, 81, 20, 20}, false, NULL},
    {'-', {116, 81, 20, 20}, true, NULL},
    {'A', {10, 101, 20, 20}, false, NULL}, {'B', {30, 101, 20, 20}, false, NULL},
    {'1', {56, 101, 20, 20}, false, NULL}, {'2', {76, 101, 20, 20}, false, NULL}, {'3', {96, 101, 20, 20}, false, NULL},
    {'+', {116, 101, 20, 20}, true, NULL},
    {K_COPY, {10, 121, 20, 20}, false, "写"}, {K_PASTE, {30, 121, 20, 20}, false, "貼"},
    {'0', {56, 121, 40, 20}, false, NULL}, {'.', {96, 121, 20, 20}, false, NULL}, {'=', {116, 121, 20, 20}, true, NULL},
};
#define NKEYS (sizeof keys / sizeof *keys)

/* キーの太い字 (8×10) と、表示の細い字 (7×12)。左端が最上位ビット */
static const unsigned char bold[128][10] = {
    ['0'] = {0x7e, 0xc3, 0xc3, 0xc3, 0xc3, 0xc3, 0xc3, 0xc3, 0xc3, 0x7e},
    ['1'] = {0x18, 0x38, 0x78, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x7e},
    ['2'] = {0x7e, 0xc3, 0xc3, 0x03, 0x06, 0x0c, 0x18, 0x30, 0x60, 0xff},
    ['3'] = {0x7e, 0xc3, 0x03, 0x03, 0x3e, 0x03, 0x03, 0x03, 0xc3, 0x7e},
    ['4'] = {0x06, 0x0e, 0x1e, 0x36, 0x66, 0xc6, 0xff, 0x06, 0x06, 0x06},
    ['5'] = {0xff, 0xc0, 0xc0, 0xfe, 0x03, 0x03, 0x03, 0x03, 0xc3, 0x7e},
    ['6'] = {0x7e, 0xc3, 0xc0, 0xc0, 0xfe, 0xc3, 0xc3, 0xc3, 0xc3, 0x7e},
    ['7'] = {0xff, 0xc3, 0x03, 0x06, 0x06, 0x0c, 0x0c, 0x18, 0x18, 0x18},
    ['8'] = {0x7e, 0xc3, 0xc3, 0xc3, 0x7e, 0xc3, 0xc3, 0xc3, 0xc3, 0x7e},
    ['9'] = {0x7e, 0xc3, 0xc3, 0xc3, 0xc3, 0x7f, 0x03, 0x03, 0xc3, 0x7e},
    ['A'] = {0x18, 0x3c, 0x66, 0xc3, 0xc3, 0xff, 0xc3, 0xc3, 0xc3, 0xc3},
    ['B'] = {0xfe, 0xc3, 0xc3, 0xc3, 0xfe, 0xc3, 0xc3, 0xc3, 0xc3, 0xfe},
    ['C'] = {0x7e, 0xc3, 0xc0, 0xc0, 0xc0, 0xc0, 0xc0, 0xc0, 0xc3, 0x7e},
    ['D'] = {0xfc, 0xc6, 0xc3, 0xc3, 0xc3, 0xc3, 0xc3, 0xc3, 0xc6, 0xfc},
    ['E'] = {0xff, 0xc0, 0xc0, 0xc0, 0xfc, 0xc0, 0xc0, 0xc0, 0xc0, 0xff},
    ['F'] = {0xff, 0xc0, 0xc0, 0xc0, 0xfc, 0xc0, 0xc0, 0xc0, 0xc0, 0xc0},
    ['.'] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x18, 0x3c, 0x3c, 0x18},
    ['+'] = {0x00, 0x18, 0x18, 0x18, 0xff, 0xff, 0x18, 0x18, 0x18, 0x00},
    ['-'] = {0x00, 0x00, 0x00, 0x00, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00},
    ['*'] = {0x00, 0xc3, 0xe7, 0x7e, 0x3c, 0x3c, 0x7e, 0xe7, 0xc3, 0x00},
    ['/'] = {0x18, 0x18, 0x00, 0x00, 0xff, 0xff, 0x00, 0x00, 0x18, 0x18},
    ['='] = {0x00, 0x00, 0xff, 0xff, 0x00, 0x00, 0xff, 0xff, 0x00, 0x00},
    ['n'] = {0x21, 0x22, 0xfa, 0x24, 0x28, 0x10, 0x20, 0x47, 0x80, 0x00},
};
static const unsigned char thin[128][12] = {
    ['-'] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7c, 0x00, 0x00, 0x00, 0x00, 0x00},
    ['.'] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x30, 0x30},
    ['0'] = {0x7c, 0x82, 0x82, 0x82, 0x82, 0x82, 0x82, 0x82, 0x82, 0x82, 0x82, 0x7c},
    ['1'] = {0x10, 0x30, 0x50, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x7c},
    ['2'] = {0x7c, 0x02, 0x02, 0x02, 0x02, 0x02, 0x7c, 0x80, 0x80, 0x80, 0x80, 0xfe},
    ['3'] = {0x7c, 0x02, 0x02, 0x02, 0x02, 0x02, 0x7c, 0x02, 0x02, 0x02, 0x02, 0x7c},
    ['4'] = {0x04, 0x0c, 0x14, 0x24, 0x24, 0x44, 0x84, 0x84, 0xfe, 0x04, 0x04, 0x04},
    ['5'] = {0xfe, 0x80, 0x80, 0x80, 0x80, 0x80, 0x7c, 0x02, 0x02, 0x02, 0x02, 0x7c},
    ['6'] = {0x7c, 0x80, 0x80, 0x80, 0x80, 0x80, 0x7c, 0x82, 0x82, 0x82, 0x82, 0x7c},
    ['7'] = {0xfe, 0x02, 0x02, 0x04, 0x04, 0x08, 0x08, 0x08, 0x10, 0x10, 0x10, 0x10},
    ['8'] = {0x7c, 0x82, 0x82, 0x82, 0x82, 0x82, 0x7c, 0x82, 0x82, 0x82, 0x82, 0x7c},
    ['9'] = {0x7c, 0x82, 0x82, 0x82, 0x82, 0x82, 0x7c, 0x02, 0x02, 0x02, 0x02, 0x7c},
    ['A'] = {0x7c, 0x82, 0x82, 0x82, 0x82, 0x82, 0xfe, 0x82, 0x82, 0x82, 0x82, 0x82},
    ['B'] = {0xf8, 0x84, 0x82, 0x82, 0x84, 0xf8, 0x84, 0x82, 0x82, 0x82, 0x84, 0xf8},
    ['C'] = {0x7c, 0x82, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x82, 0x7c},
    ['D'] = {0xf0, 0x88, 0x84, 0x82, 0x82, 0x82, 0x82, 0x82, 0x82, 0x84, 0x88, 0xf0},
    ['E'] = {0xfe, 0x80, 0x80, 0x80, 0x80, 0x80, 0xf8, 0x80, 0x80, 0x80, 0x80, 0xfe},
    ['F'] = {0xfe, 0x80, 0x80, 0x80, 0x80, 0x80, 0xf8, 0x80, 0x80, 0x80, 0x80, 0x80},
    ['O'] = {0x7c, 0x82, 0x82, 0x82, 0x82, 0x82, 0x82, 0x82, 0x82, 0x82, 0x82, 0x7c},
    ['R'] = {0xf8, 0x84, 0x82, 0x82, 0x82, 0x84, 0xf8, 0x90, 0x88, 0x84, 0x82, 0x82},
};

static void art(Canvas *v, int x, int y, const unsigned char *row, int h, enum color c)
{
    for (int j = 0; j < h; j++)
        for (int i = 0; i < 8; i++)
            if (row[j] & 0x80 >> i) dot(v, x + i, y + j, c);
}

static bool typed;         /* 演算子の後で、数を入れた */
/* 14 桁どうしの差を 14 桁で出すには、double では足りない */
typedef _Float128 Num;
static Num acc, val;       /* 演算子の左の値と、表示している値 */
static char op;            /* 押してある演算子。なければ 0 */
static char in[DIGITS + 4]; /* 入力中の数字。空なら val を表示する */
static bool neg, hex, error;

/* 桁数に収まる値にする。16 進では、値をいつも符号なしの 32 ビットで持つ */
static Num fit(Num v)
{
    if (hex) v = truncf128(v);
    if (isnan(v) || fabsf128(v) >= (Num)1e14 - .5 || (hex && (v < -2147483648.0 || v > 4294967295.0))) {
        error = true;
        return 0;
    }
    return hex ? (Num)(uint32_t)(long long)v : v;
}

/* 表示しているとおりの桁に丸める。0.3 ÷ 0.1 は、中では 2.9999999999999996 になっている */
static Num rounded(Num v)
{
    char s[40];
    char f[8];
    snprintf(f, sizeof f, "%%.%de", DIGITS - 1);
    strfromf128(s, sizeof s, f, v);
    return strtof128(s, NULL);
}

static Num entered(void)
{
    if (!*in) return val;
    Num v = hex ? (Num)strtoul(in, NULL, 16) : strtof128(in, NULL);
    return neg ? -v : v;
}

/* 表示する文字列。10 進の整数には、オリジナルと同じく小数点を付ける */
static void shown(char *s, size_t n)
{
    if (error) snprintf(s, n, "ERROR");
    else if (hex) snprintf(s, n, "%X", (unsigned int)entered());
    else if (*in) snprintf(s, n, "%s%s%s", neg ? "-" : "", in, strchr(in, '.') ? "" : ".");
    else {
        /* 小数点を除いて DIGITS 桁に収める。1 より小さい値の先頭の 0 も桁に数える */
        Num a = fabsf128(val);
        int whole = 1;
        for (Num t = a; t >= 10; t /= 10) whole++;
        char f[8];
        snprintf(f, sizeof f, "%%.%df", DIGITS > whole ? DIGITS - whole : 0);
        strfromf128(s, n, f, val);
        if (strchr(s, '.')) {
            char *e = s + strlen(s);
            while (e[-1] == '0') *--e = 0;
        } else snprintf(s + strlen(s), n - strlen(s), ".");
        if (!strcmp(s, "-0.")) strcpy(s, "0.");
    }
}

/* 受け付けたら true */
static bool digit(char c)
{
    if (error || (!hex && c >= 'A') || (hex && c == '.')) return false;
    if (!*in) neg = false;
    size_t n = strlen(in), used = n - (strchr(in, '.') != NULL);
    if (c == '.') {
        if (strchr(in, '.')) return false;
        if (!n) in[n++] = '0';
    } else {
        if (!strcmp(in, "0")) n = 0;
        else if (used >= (hex ? 8u : (size_t)DIGITS)) return false;
    }
    in[n] = c;
    in[n + 1] = 0;
    return true;
}

static void take(void)
{
    val = entered();
    *in = 0;
    neg = false;
}

/* 足し算と引き算の、打ち消し合って残った誤差を 0 にする。0.1 + 0.2 - 0.3 は、中では 0 にならない */
static Num near(Num v, Num a, Num b)
{
    return fabsf128(v) < (fabsf128(a) + fabsf128(b)) * (Num)1e-30 ? 0 : v;
}

static void calc(void)
{
    Num b = entered();
    take();
    if (hex && op) {  /* 32 ビットを超えた分は捨てる */
        uint32_t x = acc, y = b;
        if (op == '/' && !y) error = true;
        else val = op == '+' ? x + y : op == '-' ? x - y : op == '*' ? x * y : x / y;
        op = 0;
        return;
    }
    switch (op) {
    case '+': val = near(acc + b, acc, b); break;
    case '-': val = near(acc - b, acc, b); break;
    case '*': val = acc * b; break;
    case '/':
        if (b == 0) error = true;
        else val = acc / b;
        break;
    }
    val = fit(val);
    op = 0;
}

static void clear(void)
{
    acc = val = 0;
    op = 0;
    *in = 0;
    neg = error = false;
}

static void paste(const char *s)
{
    if (error) return;
    char *end;
    while (*s == ' ' || *s == '\n' || *s == '\t') s++;
    bool minus = hex && *s == '-';  /* 符号なしの変換は、負の数を大きな数にしてしまう */
    s += minus;
    if (hex && !isxdigit((unsigned char)*s)) return;
    Num v = hex ? (Num)strtoull(s, &end, 16) : strtof128(s, &end);
    if (end == s || !isfinite(v)) return;  /* inf や nan も、数として読まれる */
    if (end[strspn(end, " \t\r\n")]) return;  /* 1,234 のように、読めない文字が続くものは貼らない */
    *in = 0;
    neg = false;
    val = fit(minus ? -v : v);
    typed = true;
}

/* キーを 1 つ押した。電卓を閉じるなら false */
static bool press(char k)
{
    if ((k >= '0' && k <= '9') || (k >= 'A' && k <= 'F') || k == '.') {
        if (digit(k)) typed = true;
        return true;
    }
    switch (k) {
    case K_OFF: return false;
    case K_CLEAR: clear(); typed = false; return true;
    case K_CE:
        if (error) clear();
        *in = 0;
        neg = false;
        val = 0;
        typed = true;
        return true;
    case K_MODE:
        if (error) return true;
        take();
        hex = !hex;
        val = fit(rounded(val));
        if (op) acc = fit(rounded(acc));
        return true;
    }
    if (error) return true;
    switch (k) {
    case K_SIGN:
        if (*in && !hex) neg = !neg && strtof128(in, NULL) != 0;
        else {
            take();
            val = hex ? (Num)-(uint32_t)val : fit(-val);
        }
        typed = true;
        break;
    case '+': case '-': case '*': case '/':
        if (op && typed) calc();  /* 続けて計算する。演算子を続けて押したときは、後のほうに替える */
        else take();
        acc = val;
        op = k;
        typed = false;
        break;
    case '=': calc(); typed = false; break;
    }
    return true;
}

/* 右下に影の付いた、キーの文字 */
static void label(Canvas *v, const struct key *k)
{
    const Rect *r = &k->r;
    enum color c = k->dark ? W : K, shade = k->dark ? K : W;
    if (k->id == K_COPY || k->id == K_PASTE) {
        for (int i = 1; i >= 0; i--) text(v, r->x + 4 + i, r->y + 4 + i, 12, k->label, i ? shade : c);
        return;
    }
    const char *s = k->id == K_CLEAR ? "C" : k->id == K_CE ? "CE" : (char[]){k->id, 0};
    int n = strlen(s), x = r->x + (r->w - 9 * n) / 2 + 1, y = r->y + 5;
    for (int i = 1; i >= 0; i--)
        for (int j = 0; j < n; j++)
            art(v, x + 9 * j + i, y + i, bold[(unsigned char)s[j]], 10, i ? shade : c);
}

static void draw_key(Canvas *v, const struct key *k, bool down)
{
    const Rect *r = &k->r;
    int x1 = r->x + r->w - 1, y1 = r->y + r->h - 1;
    fill(v, r->x, r->y, x1, y1, K);
    if (!down) {
        fill(v, r->x, r->y, x1 - 1, y1 - 1, W);
        dot(v, x1, r->y, D);
        dot(v, r->x, y1, D);
        fill(v, r->x + 1, r->y + 1, x1 - 1, y1 - 1, k->dark ? D : L);
    } else {
        fill(v, r->x + 2, r->y + 2, x1 - 1, y1 - 1, D);
        fill(v, r->x + 3, r->y + 3, x1 - 2, y1 - 2, k->dark ? D : L);
    }
    if (r->h < 20) {  /* OFF と HEX は細い文字で書く */
        const char *s = k->label ? k->label : hex ? "DEC" : "HEX";
        text(v, r->x + 3, r->y + 3, 18, s, K);
        text(v, r->x + 2, r->y + 2, 18, s, W);
    } else label(v, k);
}

static void draw(Window w, const struct key *down)
{
    Canvas v = canvas_new(CW, CH, K);
    fill(&v, 1, 1, 142, 146, D);
    fill(&v, 1, 1, 141, 145, W);
    fill(&v, 2, 2, 140, 144, D);
    fill(&v, 3, 3, 140, 144, K);
    fill(&v, 4, 4, 140, 38, D);
    fill(&v, 6, 6, 137, 35, K);
    fill(&v, 7, 7, 138, 36, W);
    fill(&v, 7, 7, 137, 35, D);
    fill(&v, 7, 7, 136, 34, W);
    fill(&v, 4, 40, 140, 144, L);
    fill(&v, 4, 40, 4, 144, D);
    char s[64];
    if (!error) {
        text(&v, 10, 9, 30, hex ? "HEX" : "DEC", K);
        text(&v, 64, 9, 12, op == '+' ? "＋" : op == '-' ? "−" : op == '*' ? "×" : op == '/' ? "÷" : "", K);
    }
    shown(s, sizeof s);
    int n = strlen(s), x = error ? 52 : 134 - 8 * n;
    for (int i = 0; i < n; i++) art(&v, x + 8 * i, 21, thin[(unsigned char)s[i]], 12, K);
    for (size_t i = 0; i < NKEYS; i++) draw_key(&v, &keys[i], &keys[i] == down);
    blit(&v, w, 0, 0, 0);
    canvas_free(&v);
}

/* キーボードのキーを、電卓のキーに直す。なければ 0 */
static char typed_key(XKeyEvent *e)
{
    char s[8] = "";
    KeySym k;
    int n = XLookupString(e, s, sizeof s - 1, &k, NULL);
    if (e->state & ControlMask) {
        k = XLookupKeysym(e, 0);  /* CapsLock が入っていても同じ */
        return k == XK_c ? K_COPY : k == XK_v ? K_PASTE : 0;
    }
    switch (k) {
    case XK_Return: case XK_KP_Enter: return '=';
    case XK_Escape: case XK_Delete: return K_CLEAR;
    case XK_BackSpace: return K_CE;
    case XK_KP_Decimal: case XK_KP_Separator: return '.';
    }
    if (n != 1) return 0;
    char c = s[0];
    if (c >= 'a' && c <= 'f') c -= 'a' - 'A';
    if (c == 'h' || c == 'H') return K_MODE;
    if (c == ',') return '.';
    return c && strchr("0123456789ABCDEF.+-*/=", c) ? c : 0;
}

int calc_main(void)
{
    Window w = app_window("calc", "電卓", CW, CH, APP_BARE);
    static const Rect shape[] = {{0, 0, 144, 3}, {0, 3, CW, 145}, {3, 148, CW - 3, 1}};
    app_shape(w, shape, 3);
    XMapWindow(dpy, w);
    const struct key *held = NULL, *down = NULL;  /* 押しているキーと、押した表示になっているキー */
    for (;;) {
        XEvent e;
        char act = 0;
        if (!app_event(&e, -1) || app_clipboard(&e)) continue;
        if (app_closed(&e)) break;
        if (e.type == Expose && !e.xexpose.count) draw(w, down);
        if (e.type == KeyPress) act = typed_key(&e.xkey);
        if (e.type == ButtonPress && e.xbutton.button == Button1) {
            held = NULL;
            for (size_t i = 0; i < NKEYS; i++)
                if (app_in(&keys[i].r, e.xbutton.x, e.xbutton.y)) held = &keys[i];
            down = held;
            if (held) draw(w, down);
            else app_move(&e.xbutton);
        }
        if (e.type == MotionNotify && held) {
            const struct key *k = app_in(&held->r, e.xmotion.x, e.xmotion.y) ? held : NULL;
            if (k != down) draw(w, down = k);
        }
        if (e.type == ButtonRelease && e.xbutton.button == Button1 && held) {
            if (app_in(&held->r, e.xbutton.x, e.xbutton.y)) act = held->id;
            held = down = NULL;
            draw(w, NULL);
        }
        if (!act) continue;
        if (act == K_COPY) {
            char s[64];
            shown(s, sizeof s);
            size_t n = strlen(s);
            if (n && s[n - 1] == '.') s[n - 1] = 0;
            if (!error) app_copy(w, s, app_time(&e));
        } else if (act == K_PASTE) {
            char *s = app_paste(w, app_time(&e));
            if (s) paste(s);
            free(s);
        } else if (!press(act)) break;
        draw(w, down);
    }
    XCloseDisplay(dpy);
    return 0;
}
