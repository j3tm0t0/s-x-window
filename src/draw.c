/* 5 色の Canvas への描画と、整数倍に拡大した転送 */
#include "sxw.h"
#include <errno.h>
#include <iconv.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

struct glyph {
    uint16_t code;
    uint8_t w;
    uint16_t row[12];  /* 左端が最上位ビット */
};
#include "font12.inc"

unsigned long pixel[NCOLORS];
Cursor cursor_arrow;

#define PALETTE { \
    [K] = {0x03, 0x03, 0x03}, [D] = {0x75, 0x7c, 0x7c}, [L] = {0xaa, 0xb9, 0xb9}, \
    [W] = {0xde, 0xee, 0xee}, [G] = {0x03, 0xee, 0x03}, \
}
static uint8_t rgb[NCOLORS][3] = PALETTE;

void draw_color(int i, int r, int g, int b)
{
    rgb[i][0] = r;
    rgb[i][1] = g;
    rgb[i][2] = b;
}

static XColor xcolor(enum color c)
{
    return (XColor){.red = rgb[c][0] * 257, .green = rgb[c][1] * 257, .blue = rgb[c][2] * 257,
                    .flags = DoRed | DoGreen | DoBlue};
}

Canvas canvas_new(int w, int h, enum color c)
{
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    Canvas v = {w, h, malloc((size_t)w * h)};
    if (!v.p) {
        perror("s-x-window");
        exit(1);
    }
    memset(v.p, c, (size_t)w * h);
    return v;
}

void canvas_free(Canvas *c)
{
    free(c->p);
    c->p = NULL;
}

void dot(Canvas *c, int x, int y, enum color col)
{
    if (x >= 0 && y >= 0 && x < c->w && y < c->h) c->p[y * c->w + x] = col;
}

void fill(Canvas *c, int x0, int y0, int x1, int y1, enum color col)
{
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++) dot(c, x, y, col);
}

/* UTF-8 を 1 文字読む。壊れた列は 1 バイトずつ U+FFFD にする */
static uint32_t next_char(const char **s)
{
    const unsigned char *p = (const unsigned char *)*s;
    uint32_t u = *p;
    int n = 0;
    if (u >= 0xf0 && u < 0xf8) u &= 7, n = 3;
    else if (u >= 0xe0 && u < 0xf0) u &= 15, n = 2;
    else if (u >= 0xc0 && u < 0xe0) u &= 31, n = 1;
    else if (u >= 0x80) u = 0xfffd;
    for (int i = 1; i <= n; i++) {
        if ((p[i] & 0xc0) != 0x80) {
            *s += 1;
            return 0xfffd;
        }
        u = u << 6 | (p[i] & 0x3f);
    }
    static const uint32_t least[] = {0, 0x80, 0x800, 0x10000};
    if (u < least[n] || u > 0x10ffff || (u >= 0xd800 && u < 0xe000)) {  /* 短く書けるものを長く書いた列など */
        *s += 1;
        return 0xfffd;
    }
    *s += n + 1;
    return u;
}

static int by_code(const void *a, const void *b)
{
    int d = ((const struct glyph *)a)->code - ((const struct glyph *)b)->code;
    return d ? d : memcmp(a, b, sizeof(struct glyph));
}

static struct glyph *extra;  /* 設定ファイルで指定したフォント。内蔵のものより先に探す */
static int nextra, room;

static const struct glyph *search(const struct glyph *t, size_t n, uint32_t u);

#ifdef SXW_WAYLAND
void draw_reset(void)
{
    static const uint8_t def[NCOLORS][3] = PALETTE;
    memcpy(rgb, def, sizeof rgb);
    nextra = 0;
}
#endif

static uint16_t to_unicode(iconv_t cd, unsigned int code)
{
    if (cd == (iconv_t)-1) return code >= 0xa1 && code <= 0xdf ? code - 0xa1 + 0xff61 : code;
    char in[2] = {code >> 8 | 0x80, code | 0x80}, *p = in;
    unsigned char out[4];
    char *q = (char *)out;
    size_t ni = 2, no = sizeof out;
    if (iconv(cd, &p, &ni, &q, &no) == (size_t)-1 || no) return 0;
    return out[0] || out[1] ? 0 : out[2] << 8 | out[3];
}

/* BDF を読み、内蔵のフォントより優先して使う。失敗したら理由を返す */
const char *font_load(const char *path)
{
    FILE *f = fopen(path, "re");
    if (!f) return strerror(errno);
    enum { UNICODE, LATIN1, KANA, KANJI } set = LATIN1;
    iconv_t cd = (iconv_t)-1;
    char line[1024], name[64];
    int ascent = 10, code = -1, w = 0, bw = 0, bh = 0, bx = 0, by = 0, row = -1, added = 0, fw, fh, fx, fy;
    struct glyph g = {0};
    const char *why = NULL;
    while (!why && fgets(line, sizeof line, f)) {
        unsigned int bits;
        if (row >= 0 && row < bh && sscanf(line, "%x", &bits) == 1) {
            int y = ascent - by - bh + row++;
            if (bw <= 8) bits <<= 8;
            if (y >= 0 && y < 12 && bx > -16 && bx < 16) g.row[y] = bx < 0 ? bits << -bx : bits >> bx;
        } else if (sscanf(line, "FONTBOUNDINGBOX %d %d %d %d", &fw, &fh, &fx, &fy) == 4) {
            ascent = fh + fy;
            if (fh > 12 || fw > 16) why = "高さ 12、幅 16 ドットまでのフォントしか使えない";
        } else if (sscanf(line, "FONT_ASCENT %d", &ascent) == 1) {
        } else if (sscanf(line, "CHARSET_REGISTRY \"%63[^\"]", name) == 1) {
            if (!strncasecmp(name, "ISO10646", 8)) set = UNICODE;
            else if (!strncasecmp(name, "ISO8859", 7)) set = LATIN1;
            else if (!strncasecmp(name, "JISX0201", 8)) set = KANA;
            else if (!strncasecmp(name, "JISX0208", 8)) set = KANJI;
            else why = "文字集合が ISO10646、ISO8859、JISX0201、JISX0208 のどれでもない";
            if (set == KANJI && cd == (iconv_t)-1 && (cd = iconv_open("UTF-32BE", "EUC-JP")) == (iconv_t)-1)
                why = "JISX0208 を変換できない";
        } else if (sscanf(line, "ENCODING %d", &code) == 1) {
            g = (struct glyph){0};
            w = bw = bh = bx = by = 0;
            row = -1;
        } else if (sscanf(line, "DWIDTH %d", &w) == 1) {
        } else if (sscanf(line, "BBX %d %d %d %d", &bw, &bh, &bx, &by) == 4) {
        } else if (!strncmp(line, "BITMAP", 6)) {
            row = 0;
        } else if (!strncmp(line, "ENDCHAR", 7) && code >= 0 && code <= 0xffff) {
            row = -1;
            g.code = set == UNICODE || set == LATIN1 ? code : to_unicode(cd, code);
            if (w < 1) w = bw;
            g.w = w < 0 ? 0 : w > 16 ? 16 : w;
            if (g.code < 0x20) continue;
            if (nextra == room) {
                struct glyph *p = realloc(extra, (room + 256) * sizeof *p);
                if (!p) break;
                extra = p;
                room += 256;
            }
            extra[nextra++] = g;
            added++;
        }
    }
    fclose(f);
    if (cd != (iconv_t)-1) iconv_close(cd);
    if (why) nextra -= added;  /* 読めないフォントは、途中までの文字も使わない */
    else {  /* 先に読んだフォントを優先する。同じフォントの中で重なっているものは、1 つだけ残す */
        const int old = nextra - added;
        int n = old;
        if (added) qsort(extra + old, added, sizeof *extra, by_code);
        for (int i = old; i < nextra; i++)
            if (!search(extra, old, extra[i].code) && (n == old || extra[n - 1].code != extra[i].code)) extra[n++] = extra[i];
        nextra = n;
        if (nextra) qsort(extra, nextra, sizeof *extra, by_code);
    }
    return why ? why : added ? NULL : "文字が入っていない";
}

static const struct glyph *search(const struct glyph *t, size_t n, uint32_t u)
{
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t m = (lo + hi) / 2;
        if (t[m].code == u) return &t[m];
        if (t[m].code < u) lo = m + 1;
        else hi = m;
    }
    return NULL;
}

static const struct glyph *glyph(uint32_t u)
{
    const struct glyph *g = search(extra, nextra, u);
    if (!g) g = search(font12, sizeof font12 / sizeof *font12, u);
    if (g) return g;
    /* 幅のない文字 (結合文字、異体字の指定など) は描かない */
    if (u < 0x20 || (u >= 0x300 && u < 0x370) || (u >= 0x200b && u <= 0x200f) || (u >= 0xfe00 && u <= 0xfe0f) ||
        u == 0xfeff || u == 0x3099 || u == 0x309a)
        return NULL;
    return glyph(0x3013);  /* 〓 */
}

/* 1 文字進めて、その幅を返す */
int text_next(const char **s)
{
    const struct glyph *g = glyph(next_char(s));
    return g ? g->w : 0;
}

int text_width(const char *s)
{
    int w = 0;
    while (s && *s) {
        const struct glyph *g = glyph(next_char(&s));
        if (g) w += g->w;
    }
    return w;
}

static void stamp(Canvas *c, int x, int y, const struct glyph *g, enum color col)
{
    for (int j = 0; j < 12; j++)
        for (int i = 0; i < g->w; i++)
            if (g->row[j] & 0x8000 >> i) dot(c, x + i, y + j, col);
}

/* 内蔵のフォントでは全角の文字を、半角の絵で描く。絵がないか、設定ファイルのフォントにある文字なら false */
bool text_half(Canvas *c, int x, int y, uint32_t u, enum color col)
{
    const struct glyph *g = search(extra, nextra, u) ? NULL : search(half12, sizeof half12 / sizeof *half12, u);
    if (g) stamp(c, x, y, g, col);
    return g;
}

void text(Canvas *c, int x, int y, int max_w, const char *s, enum color col)
{
    int end = x + max_w;
    while (s && *s) {
        const struct glyph *g = glyph(next_char(&s));
        if (!g) continue;
        if (x + g->w > end) break;
        stamp(c, x, y, g, col);
        x += g->w;
    }
}

/* Canvas を scale 倍して転送する。pad は、ウィンドウの幅が scale で割り切れないときの余りの画素数。
   左から 5 列目 (タイトルバーの無地の部分) を広げて吸収する。 */
void blit(const Canvas *c, Drawable d, int px, int py, int pad)
{
    static GC gc;
    if (!gc) gc = XCreateGC(dpy, root, 0, NULL);
    int w = c->w * scale + pad;
    XImage *im = XCreateImage(dpy, DefaultVisual(dpy, screen), DefaultDepth(dpy, screen), ZPixmap, 0, NULL, w,
                              c->h * scale, 32, 0);
    if (!im || !(im->data = malloc((size_t)im->bytes_per_line * im->height))) {
        if (im) XDestroyImage(im);
        return;
    }
    int wide = c->w > 4 ? 4 : c->w - 1;
    for (int y = 0; y < c->h; y++) {
        for (int x = 0, X = 0; x < c->w; x++)
            for (int n = scale + (x == wide ? pad : 0); n > 0; n--)
                XPutPixel(im, X++, y * scale, pixel[c->p[y * c->w + x]]);
        for (int n = 1; n < scale; n++)
            memcpy(im->data + (size_t)im->bytes_per_line * (y * scale + n),
                   im->data + (size_t)im->bytes_per_line * (y * scale), im->bytes_per_line);
    }
    XPutImage(dpy, d, gc, im, 0, 0, px, py, w, c->h * scale);
    XDestroyImage(im);
}

static const char *const arrow[] = {
    "#...........", "##..........", "#o#.........", "#oo#........", "#ooo#.......", "#oooo#......",
    "#ooooo#.....", "#oooooo#....", "#ooooooo#...", "#oooooooo#..", "#ooooooooo#.", "#ooo########",
    "#oo#........", "#o#.........", "##..........", "#...........",
};

static Cursor make_cursor(void)
{
    int w = 12 * scale, h = 16 * scale;
    Pixmap src = XCreatePixmap(dpy, root, w, h, 1), mask = XCreatePixmap(dpy, root, w, h, 1);
    GC gc = XCreateGC(dpy, src, 0, NULL);
    XFillRectangle(dpy, src, gc, 0, 0, w, h);
    XFillRectangle(dpy, mask, gc, 0, 0, w, h);
    XSetForeground(dpy, gc, 1);
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 12; x++) {
            if (arrow[y][x] == '.') continue;
            XFillRectangle(dpy, mask, gc, x * scale, y * scale, scale, scale);
            if (arrow[y][x] == 'o') XFillRectangle(dpy, src, gc, x * scale, y * scale, scale, scale);
        }
    XColor fg = xcolor(W), bg = xcolor(K);
    Cursor cur = XCreatePixmapCursor(dpy, src, mask, &fg, &bg, 0, 0);
    XFreeGC(dpy, gc);
    XFreePixmap(dpy, src);
    XFreePixmap(dpy, mask);
    return cur;
}

void draw_init(void)
{
    for (int i = 0; i < NCOLORS; i++) {
        XColor c = xcolor(i);
        pixel[i] = XAllocColor(dpy, DefaultColormap(dpy, screen), &c) ? c.pixel
                   : i == K                                          ? BlackPixel(dpy, screen)
                                                                     : WhitePixel(dpy, screen);
    }
    cursor_arrow = make_cursor();
}
