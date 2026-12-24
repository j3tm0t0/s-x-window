/* ファイル窓、ドライブトレイ、ごみ箱 */
#define _GNU_SOURCE
#include "sxw.h"
#include <X11/Xatom.h>
#include <X11/keysym.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <fcntl.h>
#include <ftw.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/vfs.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define HEAD 21         /* 上の欄の高さ。境目の線を含む */
#define CELL_W 80
#define CELL_H 56
#define DOUBLE_MS 500

enum kind { DIR_WINDOW, TRASH_WINDOW, DRIVE_WINDOW };

/* 名前が同じでも、別のファイルに替わっていないかを見分ける。番号は使い回されるので、作った時刻も比べる */
typedef struct {
    unsigned long long dev, ino;
    long long sec, nsec;
} Id;

typedef struct {
    char *name;         /* 表示する名前。フォルダとごみ箱では、ファイルの名前でもある */
    char *path;         /* ドライブトレイで開くもの。NULL ならごみ箱 */
    char *device;       /* 取り出せるドライブの装置 */
    enum { FOLDER, FILE_, PROGRAM, DRIVE, HOME, TRASH } type;
    bool sel;
    Id id;
} Item;

static enum kind kind;
static char here[4096];       /* 表示しているフォルダ */
static Window win;
static int cw = 384, ch = 240;
static Item *item;
static int nitem, cursor = -1;
static Scroll bar;
static bool back_down;
static const Rect back = {4, 2, 18, 16};
static struct timespec stamp;
static Id place;              /* 表示しているフォルダの番号。ドライブが外れると、同じ場所に別のフォルダが見える */
static pid_t job;             /* コピーなどをしている子プロセス */
static const char *job_name = "";
static const char *trouble;   /* 読めない理由 */

static void redraw(void);

/* ---- 拡張子ごとの設定。読んだものを覚えておく ---- */

static struct { char name[TYPE_NAME]; bool there; Type t; } *known;
static int nknown;
static struct timespec types_stamp;

static const Type *type_for(const Item *it)
{
    char name[TYPE_NAME];
    const char *ext = type_of(it->name);
    if (!ext || !type_name(name, ext)) return NULL;
    for (int i = 0; i < nknown; i++)
        if (!strcmp(known[i].name, name)) return known[i].there ? &known[i].t : NULL;
    void *p = realloc(known, (nknown + 1) * sizeof *known);
    if (!p) return NULL;
    known = p;
    strcpy(known[nknown].name, name);
    known[nknown].there = type_load(name, &known[nknown].t);
    nknown++;
    return known[nknown - 1].there ? &known[nknown - 1].t : NULL;
}

/* アイコンメンテで変わっていれば、覚えたものを捨てて true */
static bool types_changed(void)
{
    char dir[4096];
    struct stat st = {0};
    if (types_dir(dir, sizeof dir)) stat(dir, &st);
    if (st.st_mtim.tv_sec == types_stamp.tv_sec && st.st_mtim.tv_nsec == types_stamp.tv_nsec) return false;
    types_stamp = st.st_mtim;
    nknown = 0;
    return true;
}

/* ---- 絵。45×30 の範囲に描く ---- */

static void box(Canvas *v, int x0, int y0, int x1, int y1, enum color face)
{
    fill(v, x0, y0, x1, y1, K);
    fill(v, x0 + 1, y0 + 1, x1 - 1, y1 - 1, D);
    fill(v, x0 + 1, y0 + 1, x1 - 2, y1 - 2, W);
    fill(v, x0 + 2, y0 + 2, x1 - 2, y1 - 2, face);
}

/* iconmnt.c でも使う */
void draw_paper(Canvas *v, int x, int y)
{
    box(v, x + 12, y + 1, x + 33, y + 28, W);
    for (int i = 0; i < 6; i++) {  /* 折った角 */
        fill(v, x + 28 + i, y + 1 + i, x + 33, y + 1 + i, L);
        dot(v, x + 28 + i, y + 1 + i, K);
    }
    for (int i = 0; i < 5; i++) fill(v, x + 16, y + 9 + 4 * i, x + (i == 4 ? 23 : 29), y + 9 + 4 * i, D);
}

/* 次の 2 つは desktop.c でも使う */
void draw_home(Canvas *v, int x, int y)
{
    for (int i = 0; i < 13; i++) {
        fill(v, x + 22 - i, y + 2 + i, x + 22 + i, y + 2 + i, K);
        if (i > 1) fill(v, x + 24 - i, y + 2 + i, x + 20 + i, y + 2 + i, D);
    }
    box(v, x + 13, y + 14, x + 31, y + 28, L);
    fill(v, x + 20, y + 19, x + 24, y + 26, K);
}

/* 掃除機 */
void draw_cleaner(Canvas *v, int x, int y)
{
    static const int8_t hose[][2] = {{8, 21}, {5, 17}, {6, 12}, {11, 9}, {17, 8}, {22, 10}, {25, 14}};
    for (int pass = 1; pass >= 0; pass--)
        for (size_t i = 0; i + 1 < sizeof hose / sizeof *hose; i++)
            for (int n = 0; n <= 6; n++) {
                int hx = x + hose[i][0] + (hose[i + 1][0] - hose[i][0]) * n / 6;
                int hy = y + hose[i][1] + (hose[i + 1][1] - hose[i][1]) * n / 6;
                fill(v, hx - pass, hy - pass, hx + 1 + pass, hy + 1 + pass, pass ? K : W);
            }
    for (int j = 0; j < 14; j++) {  /* 本体 */
        static const int8_t in[] = {7, 5, 3, 2, 1, 1, 0, 0, 0, 0, 0, 0, 1, 2};
        int l = x + 20 + in[j], r = x + 42 - in[j] / 2;
        fill(v, l, y + 12 + j, r, y + 12 + j, K);
        if (j && j < 13) fill(v, l + 1, y + 12 + j, r - 1, y + 12 + j, j < 4 ? W : j > 10 ? D : L);
    }
    fill(v, x + 24, y + 19, x + 38, y + 19, D);
    for (int k = 0; k < 2; k++) {  /* 車輪 */
        int wx = x + 23 + 13 * k;
        fill(v, wx, y + 24, wx + 4, y + 27, K);
        fill(v, wx + 1, y + 25, wx + 2, y + 26, W);
    }
    box(v, x + 2, y + 21, x + 15, y + 27, L);  /* 吸い込み口 */
}

static void picture(Canvas *v, const Item *it, int x, int y)
{
    const Type *t = it->type == FILE_ || it->type == PROGRAM ? type_for(it) : NULL;
    if (t && t->drawn) {
        for (int j = 0; j < ICON_H; j++)
            for (int i = 0; i < ICON_W; i++) dot(v, x + i, y + j, t->dot[j][i]);
        return;
    }
    switch (it->type) {
    case FOLDER:
        box(v, x + 6, y + 3, x + 20, y + 12, L);
        box(v, x + 6, y + 7, x + 38, y + 27, L);
        fill(v, x + 9, y + 11, x + 35, y + 11, D);
        fill(v, x + 9, y + 12, x + 35, y + 12, W);
        break;
    case FILE_: draw_paper(v, x, y); break;
    case PROGRAM:
        box(v, x + 7, y + 3, x + 37, y + 26, L);
        fill(v, x + 9, y + 5, x + 35, y + 8, D);
        fill(v, x + 32, y + 6, x + 34, y + 7, W);
        fill(v, x + 11, y + 12, x + 33, y + 22, K);
        fill(v, x + 13, y + 14, x + 15, y + 15, G);
        fill(v, x + 15, y + 16, x + 17, y + 17, G);
        fill(v, x + 13, y + 18, x + 15, y + 19, G);
        fill(v, x + 19, y + 19, x + 24, y + 19, G);
        break;
    case DRIVE:
        box(v, x, y + 5, x + 44, y + 25, D);
        fill(v, x + 4, y + 13, x + 32, y + 14, K);
        fill(v, x + 4, y + 15, x + 32, y + 15, W);
        fill(v, x + 37, y + 19, x + 40, y + 20, G);
        break;
    case HOME: draw_home(v, x, y); break;
    case TRASH: draw_cleaner(v, x, y); break;
    }
}

/* ---- 一覧 ---- */

static void clear(void)
{
    for (int i = 0; i < nitem; i++) {
        free(item[i].name);
        free(item[i].path);
        free(item[i].device);
    }
    nitem = 0;
}

static void add(const char *name, const char *path, const char *device, int type)
{
    if (nitem % 64 == 0) {
        Item *p = realloc(item, (nitem + 64) * sizeof *p);
        if (!p) return;
        item = p;
    }
    item[nitem++] = (Item){strdup(name), path ? strdup(path) : NULL, device ? strdup(device) : NULL, type, false, {0}};
}

static bool identify_as(int dir, const char *path, int flags, Id *id)
{
    struct statx x;
    if (statx(dir, path, flags, STATX_INO | STATX_BTIME, &x)) return false;
    *id = (Id){(unsigned long long)x.stx_dev_major << 32 | x.stx_dev_minor, x.stx_ino, 0, 0};
    if (x.stx_mask & STATX_BTIME) id->sec = x.stx_btime.tv_sec, id->nsec = x.stx_btime.tv_nsec;
    return true;
}

static bool identify(int dir, const char *path, Id *id) { return identify_as(dir, path, AT_SYMLINK_NOFOLLOW, id); }

static bool same_id(const Id *a, const Id *b)
{
    return a->dev == b->dev && a->ino == b->ino && a->sec == b->sec && a->nsec == b->nsec;
}

/* path が、一覧に出したときのものか */
static bool still(const char *path, const Id *was)
{
    Id now;
    return identify(AT_FDCWD, path, &now) && same_id(&now, was);
}

static int by_name(const void *a, const void *b)
{
    const Item *p = a, *q = b;
    if ((p->type == FOLDER) != (q->type == FOLDER)) return p->type == FOLDER ? -1 : 1;
    int c = strcoll(p->name, q->name);
    return c ? c : strcmp(p->name, q->name);
}

/* 表示しているフォルダが、読んだときのものか。シンボリックリンクに替わっていれば、指す先で比べる */
static bool still_here(void)
{
    Id now = {0};
    identify_as(AT_FDCWD, here, 0, &now);
    return same_id(&now, &place);
}

/* dir と name をつなぐ。長すぎれば false */
static bool join(char *s, size_t n, const char *dir, const char *name)
{
    int len = snprintf(s, n, "%s%s%s", dir, dir[0] && dir[strlen(dir) - 1] == '/' ? "" : "/", name);
    return len >= 0 && (size_t)len < n;
}

/* ごみ箱の sub (files か info)。make なら作る */
static bool trash_dir(char *s, size_t n, const char *sub, bool make)
{
    const char *data = getenv("XDG_DATA_HOME"), *home = getenv("HOME");
    int len = data && *data == '/' ? snprintf(s, n, "%s/Trash/%s", data, sub)
              : home && *home == '/' ? snprintf(s, n, "%s/.local/share/Trash/%s", home, sub) : -1;
    if (len < 0 || (size_t)len >= n) return false;
    /* リンクだと、空にするときに、ごみ箱ではないところのものを消してしまう */
    struct stat st;
    char *last = strrchr(s, '/');
    *last = 0;  /* Trash そのもの */
    bool link = !lstat(s, &st) && !S_ISDIR(st.st_mode);
    *last = '/';
    link = link || (!lstat(s, &st) && !S_ISDIR(st.st_mode));
    errno = link ? ENOTDIR : 0;
    if (link) return false;
    if (!make) return true;
    for (char *p = strchr(s + 1, '/');; p = strchr(p + 1, '/')) {
        if (p) *p = 0;
        if (mkdir(s, 0700) && errno != EEXIST) return false;
        if (!p) return true;
        *p = '/';
    }
}

/* mountinfo の \040 などを元に戻す */
static void unescape(char *s)
{
    char *d = s;
    while (*s) {
        if (s[0] == '\\' && isdigit((unsigned char)s[1]) && isdigit((unsigned char)s[2]) && isdigit((unsigned char)s[3])) {
            *d++ = (s[1] - '0') << 6 | (s[2] - '0') << 3 | (s[3] - '0');
            s += 4;
        } else *d++ = *s++;
    }
    *d = 0;
}

static bool under(const char *path, const char *dir)
{
    size_t n = strlen(dir);
    return !strncmp(path, dir, n) && path[n] == '/';
}

static FILE *mounts(void)
{
    const char *from = getenv("SXW_MOUNTINFO");  /* 試験用 */
    return fopen(from ? from : "/proc/self/mountinfo", "re");
}

/* mountinfo の次の行を読む。終われば false */
static bool next_mount(FILE *f, char *at, char *dev, Id *id)
{
    char *line = NULL;
    size_t cap = 0;
    bool got = false;
    while (f && !got && getline(&line, &cap, f) > 0) {
        unsigned mount, major, minor;
        char *dash = strstr(line, " - ");
        if (!dash || sscanf(line, "%u %*s %u:%u %*s %4095s", &mount, &major, &minor, at) != 4 || sscanf(dash + 3, "%*s %4095s", dev) != 1) continue;
        unescape(at);
        unescape(dev);
        *id = (Id){(unsigned long long)major << 32 | minor, mount, 0, 0};
        got = true;
    }
    free(line);
    return got;
}

/* 一覧に出したときと同じドライブが、同じところにあるか */
static bool still_mounted(const Item *d)
{
    char at[4096], dev[4096];
    Id id;
    bool found = false;
    FILE *f = mounts();
    while (!found && next_mount(f, at, dev, &id)) found = same_id(&id, &d->id) && !strcmp(at, d->path) &&
                                                               (!d->device || !strcmp(dev, d->device));
    if (f) fclose(f);
    return found;
}

static void list_drives(void)
{
    const char *home = getenv("HOME");
    add("ごみ箱", NULL, NULL, TRASH);
    if (home) add("ホーム", home, NULL, HOME);
    add("システム", "/", NULL, DRIVE);
    char at[4096], dev[4096];
    Id id;
    FILE *f = mounts();
    while (next_mount(f, at, dev, &id)) {
        bool removable = under(at, "/media") || under(at, "/run/media");
        if (!removable && !under(at, "/mnt")) continue;
        add(strrchr(at, '/') + 1, at, removable && under(dev, "/dev") ? dev : NULL, DRIVE);
        if (nitem) item[nitem - 1].id = id;
    }
    if (f) fclose(f);
}

static void list_dir(void)
{
    char s[4096];
    trouble = NULL;
    if (kind == TRASH_WINDOW && !trash_dir(s, sizeof s, "files", false)) {
        trouble = strerror(errno);
        return;
    }
    DIR *d = opendir(here);
    if (!d) {
        if (kind != TRASH_WINDOW || errno != ENOENT) trouble = strerror(errno);
        return;
    }
    for (struct dirent *e; (e = readdir(d));) {
        struct stat st;
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (*e->d_name == '.' && kind != TRASH_WINDOW) continue;
        bool ok = !fstatat(dirfd(d), e->d_name, &st, 0);
        add(e->d_name, NULL, NULL, ok && S_ISDIR(st.st_mode) ? FOLDER
            : ok && S_ISREG(st.st_mode) && st.st_mode & 0111 ? PROGRAM : FILE_);
        if (nitem) identify(dirfd(d), e->d_name, &item[nitem - 1].id);
    }
    closedir(d);
    if (nitem) qsort(item, nitem, sizeof *item, by_name);
}

static int columns(void) { return cw - 18 >= CELL_W ? (cw - 18) / CELL_W : 1; }

static void layout(void)
{
    bar.r = (Rect){cw - 18, HEAD, SCROLL_W, ch - HEAD - 2};
    bar.total = (nitem + columns() - 1) / columns();
    bar.page = (ch - HEAD - 6) / CELL_H;
    if (bar.page < 1) bar.page = 1;
    scroll_to(&bar, bar.pos);
}

/* どちらも NULL か、同じ文字列 */
static bool alike(const char *a, const char *b)
{
    return a && b ? !strcmp(a, b) : a == b;
}

/* 読み直す。選んであったものを選び直す */
static void load(void)
{
    Item *old = item;
    int nold = nitem, was = cursor;
    char *at = was >= 0 && was < nold ? strdup(old[was].name) : NULL;
    item = NULL;
    nitem = 0;
    cursor = -1;
    struct stat st = {0};
    stat(here, &st);
    stamp = st.st_mtim;
    place = (Id){0};
    if (kind != DRIVE_WINDOW) identify_as(AT_FDCWD, here, 0, &place);
    if (kind == DRIVE_WINDOW) list_drives();
    else list_dir();
    for (int i = 0, from = 0; i < nitem; i++) {
        /* フォルダの一覧はどちらも同じ順に並んでいるので、前から順に比べる。総当たりだと、数が多いときに待たせる */
        while (kind != DRIVE_WINDOW && from < nold && by_name(&old[from], &item[i]) < 0) from++;
        for (int j = from; j < (kind == DRIVE_WINDOW || from == nold ? nold : from + 1); j++)
            if (old[j].sel && !strcmp(old[j].name, item[i].name) && same_id(&old[j].id, &item[i].id) &&
                alike(old[j].path, item[i].path) && alike(old[j].device, item[i].device)) item[i].sel = true;
        if (at && !strcmp(at, item[i].name)) cursor = i;
    }
    free(at);
    Item *now = item;
    int n = nitem;
    item = old;
    nitem = nold;
    clear();
    free(old);
    item = now;
    nitem = n;
    layout();
}

static bool changed(void)
{
    if (kind == DRIVE_WINDOW) {  /* つないだり外したりしたとき。一覧を作り直して比べる */
        Item *old = item;
        int nold = nitem;
        item = NULL;
        nitem = 0;
        list_drives();
        bool same = nitem == nold;
        for (int i = 0; same && i < nitem; i++) 
            same = alike(item[i].name, old[i].name) && alike(item[i].path, old[i].path) && alike(item[i].device, old[i].device) &&
                   same_id(&item[i].id, &old[i].id);
        clear();
        free(item);
        item = old;
        nitem = nold;
        return !same;
    }
    struct stat st = {0};
    stat(here, &st);
    return !still_here() || st.st_mtim.tv_sec != stamp.tv_sec || st.st_mtim.tv_nsec != stamp.tv_nsec;
}

/* ---- 表示 ---- */

/* 名前を幅に収まるところで切る。切ったら … を付ける */
static void shorten(char *out, size_t n, const char *s, int w)
{
    if (text_width(s) <= w) {
        snprintf(out, n, "%s", s);
        return;
    }
    const char *p = s;
    int x = 0;
    while (*p) {
        const char *q = p;
        x += text_next(&q);
        if (x > w - 12 || (size_t)(q - s) + 4 > n) break;
        p = q;
    }
    snprintf(out, n, "%.*s…", (int)(p - s), s);
}

static void redraw(void)
{
    Canvas v = canvas_new(cw, ch, L);
    int cols = columns();
    for (int i = bar.pos * cols; i < nitem && i < (bar.pos + bar.page + 1) * cols; i++) {
        int x = i % cols * CELL_W, y = HEAD + 6 + (i / cols - bar.pos) * CELL_H;
        char s[512];
        picture(&v, &item[i], x + 17, y);
        shorten(s, sizeof s, item[i].name, CELL_W - 4);
        int w = text_width(s), tx = x + (CELL_W - w) / 2 + 1;
        if (item[i].sel) fill(&v, tx - 1, y + 33, tx + w, y + 45, K);
        text(&v, tx, y + 34, w, s, item[i].sel ? W : K);
        if (i == cursor && !item[i].sel)
            for (int k = 0; k < w + 2; k += 2) dot(&v, tx - 1 + k, y + 46, K);
    }
    if (trouble) text(&v, 12, HEAD + 10, cw - 40, trouble, K);
    fill(&v, 0, 0, cw - 1, HEAD - 1, L);
    fill(&v, 2, 0, cw - 1, 0, D);
    fill(&v, 0, HEAD - 2, cw - 1, HEAD - 2, W);
    fill(&v, 0, HEAD - 1, cw - 1, HEAD - 1, K);
    char count[64], s[sizeof here];
    if (job) snprintf(count, sizeof count, "%s中", job_name);
    else snprintf(count, sizeof count, "%d 個", nitem);
    int right = cw - 8 - text_width(count), left = 8;
    app_text(&v, right, 4, count);
    if (kind == DIR_WINDOW) {
        fill(&v, back.x + 1, back.y + 1, back.x + back.w - 1, back.y + back.h - 1, K);
        fill(&v, back.x, back.y, back.x + back.w - 2, back.y + back.h - 2, back_down ? K : W);
        fill(&v, back.x + 1, back.y + 1, back.x + back.w - 2, back.y + back.h - 2, L);
        for (int i = 0; i < 5; i++) fill(&v, back.x + 6 + i, back.y + 7 - i, back.x + 6 + i, back.y + 7 + i, K);
        left = 28;
    }
    shorten(s, sizeof s, kind == DIR_WINDOW ? here : kind == TRASH_WINDOW ? "ごみ箱" : "ドライブトレイ", right - left - 8);
    app_text(&v, left, 4, s);
    scroll_draw(&v, &bar);
    blit(&v, win, 0, 0, 0);
    canvas_free(&v);
}

static int at(int px, int py)
{
    int x = px / scale, y = py / scale - HEAD - 6, cols = columns();
    if (px < 0 || py < 0 || y < 0 || x >= cols * CELL_W || x >= cw - 18 || y % CELL_H >= 48) return -1;
    if (x % CELL_W < 6 || x % CELL_W >= CELL_W - 6) return -1;
    int i = (y / CELL_H + bar.pos) * cols + x / CELL_W;
    return i < nitem ? i : -1;
}

static int selected(void)
{
    int n = 0;
    for (int i = 0; i < nitem; i++) n += item[i].sel;
    return n;
}

static void select_only(int i)
{
    for (int j = 0; j < nitem; j++) item[j].sel = j == i;
    cursor = i;
}

/* ---- 開く ---- */

static void tell(const char *title, const char *fmt, const char *what)
{
    char s[8192];
    snprintf(s, sizeof s, fmt, what);
    app_tell(win, title, s, redraw);
}

static void open_own(const char *app, const char *arg)
{
    const char *self = getenv("SXW_SELF");
    char num[8];
    snprintf(num, sizeof num, "%d", scale);
    app_run((const char *const[]){self ? self : "/proc/self/exe", "-scale", num, "-app", app, arg, NULL});
}

/* cmd の最初の語のコマンドがあるか。変数などを使ったものは調べず、あるものとする */
static bool found(const char *cmd)
{
    char word[TYPE_COMMAND];
    cmd += strspn(cmd, " \t");
    const char quote[] = {*cmd == '"' || *cmd == '\'' ? *cmd : 0, 0};
    if (*quote) {  /* 語の全体を囲んだもの */
        const size_t n = strcspn(++cmd, quote);
        if (!cmd[n] || !strchr(" \t", cmd[n + 1])) return true;
        snprintf(word, sizeof word, "%.*s", (int)n, cmd);
    } else snprintf(word, sizeof word, "%.*s", (int)strcspn(cmd, " \t"), cmd);
    if (!*word || word[strcspn(word, *quote == '\'' ? "" : *quote ? "\\$`" : "\"'\\$`;&|<>(){}*?[]~=#!")]) return true;
    /* 組み込みのコマンドもあるので、シェルに聞く */
    const pid_t p = fork();
    if (p < 0) return true;
    if (!p) {
        const int null = open("/dev/null", O_RDWR);
        dup2(null, 0), dup2(null, 1), dup2(null, 2);
        execl("/bin/sh", "sh", "-c", "command -v \"$1\"", "sh", word, (char *)NULL);
        _exit(0);
    }
    int st;
    while (waitpid(p, &st, 0) < 0)
        if (errno != EINTR) return true;
    return !WIFEXITED(st) || !WEXITSTATUS(st);
}

static void open_item(int i)
{
    const Item *it = &item[i];
    if (kind == TRASH_WINDOW) return;
    if (kind == DRIVE_WINDOW) {
        if (it->id.ino && !still_mounted(it)) {  /* 一覧に出した後で外れたか、差し替えられた */
            load();
            redraw();
        } else if (it->path) open_own("files", it->path);
        else open_own("trash", NULL);
        return;
    }
    char p[8192];
    if (!join(p, sizeof p, here, it->name)) return;
    if (it->type == FOLDER) open_own("files", p);
    else if (type_for(it) && *type_for(it)->command) {
        char cmd[TYPE_COMMAND + 8];
        snprintf(cmd, sizeof cmd, "%s \"$1\"", type_for(it)->command);
        if (found(cmd)) app_run((const char *const[]){"/bin/sh", "-c", cmd, "sh", p, NULL});
        else tell("ファイル窓", "コマンド「%s」が見つからない。アイコンメンテで直せる", type_for(it)->command);
    }
    else if (!app_run((const char *const[]){"xdg-open", p, NULL}))
        tell("ファイル窓", "%s がないので、開けない", "xdg-open");
}

/* ---- 子プロセスで行う仕事 ---- */

/* 中身が変わったかを見分けるもの。strict には ctime も入れる。ctime は、名前を変えたときと、ハードリンクの 1 つを
   消したときにも変わるので、動かす前だけ比べる */
typedef struct {
    unsigned long long sum, strict;
    unsigned long long shape;  /* 種類と大きさだけ。写したものと比べる */
    bool locked;  /* 書き込めないフォルダに中身があり、消しきれない */
} Look;

typedef struct {
    char *from, *to;
    char *info;      /* 終わったら消す、ごみ箱の記録 */
    char *undo;      /* 移せなかったら消す、ごみ箱の記録 */
    Id record;       /* info か undo の、決めたときのもの */
    Id was;          /* 選んだときのもの。確かめないなら 0 */
    Id into;         /* 貼り付け先のフォルダ。確かめないなら 0 */
    Id folder;       /* コピーしたときに入っていたフォルダ。確かめないなら 0 */
    Look seen;       /* 消すと決めたときの中身 */
    bool same;       /* 消し始めたとき、それから変わっていなかった */
} Move;
static Move *todo;
static int ntodo;

static Move *plan(const char *from, const char *to, const char *info)
{
    Move *p = realloc(todo, (ntodo + 1) * sizeof *p);
    if (!p) return NULL;
    todo = p;
    todo[ntodo] = (Move){.from = strdup(from), .to = to ? strdup(to) : NULL, .info = info ? strdup(info) : NULL};
    if (info) identify(AT_FDCWD, info, &todo[ntodo].record);
    return &todo[ntodo++];
}

/* ごみ箱の記録を消す。フォルダごと別のものに替わっていれば、ほかの記録を消さないように、何もしない */
static void drop_record(const char *path, const Id *was)
{
    char dir[8192];
    const char *name = strrchr(path, '/');
    Id now;
    if (!name || snprintf(dir, sizeof dir, "%.*s", (int)(name - path), path) >= (int)sizeof dir) return;
    const int fd = open(dir, O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return;
    if (was->ino && identify(fd, name + 1, &now) && same_id(&now, was)) unlinkat(fd, name + 1, 0);
    close(fd);
}

static bool exists(const char *p)
{
    struct stat st;
    return !lstat(p, &st) || errno != ENOENT;
}

/* 行き先に何かあれば、上書きせずに失敗する */
static int rename_new(const char *from, const char *to)
{
    if (!renameat2(AT_FDCWD, from, AT_FDCWD, to, RENAME_NOREPLACE)) return 0;
    if (errno != EINVAL && errno != ENOSYS) return -1;
    struct stat st;
    if (lstat(from, &st)) return -1;
    if (S_ISDIR(st.st_mode)) {  /* 空のフォルダを先に作り、置き換える。ほかのアプリが何か入れていれば、失敗する */
        if (mkdir(to, 0700)) return -1;
        if (!rename(from, to)) return 0;
        const int why = errno;
        rmdir(to);
        return errno = why, -1;
    }
    if (!link(from, to)) return unlink(from);
    if (errno == EEXIST) return -1;
    /* exFAT などでは、リンクも作れない。空のファイルで名前を取り、置き換える直前に、そのままかを確かめる */
    struct stat own, now;
    const int fd = open(to, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    const bool ok = !fstat(fd, &own);
    close(fd);
#define MINE (ok && !lstat(to, &now) && now.st_dev == own.st_dev && now.st_ino == own.st_ino && !now.st_size)
    if (MINE && !rename(from, to)) return 0;
    const int why = errno;
    if (MINE) unlink(to);
#undef MINE
    return errno = why ? why : EEXIST, -1;
}

/* a と b が同じマウントにあるか。同じファイルシステムの別の場所をつないだもの (bind マウント) も、別のものとして扱う */
static bool same_mount(const char *a, const char *b)
{
    struct statx x, y;
    return !statx(AT_FDCWD, a, 0, STATX_MNT_ID, &x) && !statx(AT_FDCWD, b, 0, STATX_MNT_ID, &y) &&
           (x.stx_mask & y.stx_mask & STATX_MNT_ID ? x.stx_mnt_id == y.stx_mnt_id
                                                   : x.stx_dev_major == y.stx_dev_major && x.stx_dev_minor == y.stx_dev_minor);
}

/* path か、その下に、マウントしたものがあるか。rm の --one-file-system は、同じファイルシステムの別の場所をマウント
   したもの (mount --bind) には入ってしまう */
static bool mounted_below(const char *path)
{
    char dir[8192], real[PATH_MAX + 260], at[4096], *line = NULL;
    const char *name = strrchr(path, '/');
    size_t cap = 0;
    if (!name || snprintf(dir, sizeof dir, "%.*s", name == path ? 1 : (int)(name - path), path) >= (int)sizeof dir ||
        !realpath(dir, real))
        return true;
    if (!strcmp(real, "/")) *real = 0;
    strncat(real, name, 256);
    const char *test = getenv("SXW_MOUNTINFO");  /* 試験用 */
    FILE *f = test ? fopen(test, "re") : NULL;
    if (!f) f = fopen("/proc/self/mountinfo", "re");
    if (!f) return true;
    bool found = false;
    while (!found && getline(&line, &cap, f) > 0) {
        if (sscanf(line, "%*s %*s %*s %*s %4095s", at) != 1) continue;
        unescape(at);
        found = !strcmp(at, real) || under(at, real);
    }
    free(line);
    fclose(f);
    return found;
}

/* op は cp、rm。終わるのを待つ */
static bool perform(char op, const char *from, const char *to)
{
    if (op == 'r' && mounted_below(from)) return false;
    pid_t p = fork();
    if (!p) {
        if (op == 'c') execlp("cp", "cp", "-a", "-T", "--update=none-fail", "--", from, to, (char *)NULL);
        /* 26.04 で /usr/bin にある cp と rm は GNU 版。Rust 版の rm は --one-file-system を扱わない */
        if (op == 'r') execlp("rm", "rm", "-rf", "--one-file-system", "--", from, (char *)NULL);
        _exit(127);
    }
    int st = 1;
    while (p > 0 && waitpid(p, &st, 0) < 0 && errno == EINTR) {}
    return p > 0 && !st;
}

/* path とその下の、名前、番号、大きさ、変わった時刻をまとめた値。並びは、同じフォルダなら変わらない */
static Look look;

static void mix(unsigned long long *sum, const void *p, size_t n)
{
    for (const unsigned char *c = p; n--; c++) *sum = (*sum ^ *c) * 1099511628211ull;
}

static size_t root_length;

static int visit(const char *path, const struct stat *st, int type, struct FTW *at)
{
    if (type == FTW_DNR || type == FTW_NS) look.locked = true;  /* 中を調べられない */
    mix(&look.sum, path + root_length, strlen(path + root_length) + 1);
    mix(&look.sum, &st->st_ino, sizeof st->st_ino);
    mix(&look.sum, &st->st_size, sizeof st->st_size);
    mix(&look.sum, &st->st_mtim, sizeof st->st_mtim);
    mix(&look.strict, &st->st_ctim, sizeof st->st_ctim);
    /* 写したものと比べる。並ぶ順はファイルシステムで違うので、順に関係なく足す */
    unsigned long long one = 14695981039346656037ull;
    const long long is[] = {at->level, st->st_mode & S_IFMT, S_ISDIR(st->st_mode) ? 0 : st->st_size};
    mix(&one, is, sizeof is);
    look.shape += one;
    if (at->level) {
        static char dir[8192];
        snprintf(dir, sizeof dir, "%.*s", at->base, path);
        if (access(dir, W_OK | X_OK)) look.locked = true;
    }
    return 0;
}

/* 最後に list_all で調べたものの一覧。上のフォルダから順に並ぶ */
static struct { char *path; struct stat st; } *listed;
static int nlisted;

static int visit_list(const char *path, const struct stat *st, int type, struct FTW *at)
{
    (void)type, (void)at;
    void *p = nlisted % 256 ? listed : realloc(listed, (nlisted + 256) * sizeof *listed);
    if (!p) return 1;
    listed = p;
    listed[nlisted].st = *st;
    return !(listed[nlisted].path = strdup(path)) || !++nlisted;
}

/* path とその下の一覧を作る */
static bool list_all(const char *path)
{
    while (nlisted) free(listed[--nlisted].path);
    return !nftw(path, visit_list, 32, FTW_PHYS | FTW_MOUNT);
}

static bool measure(const char *path, Look *out)
{
    look = (Look){.sum = 14695981039346656037ull, .strict = 14695981039346656037ull};
    root_length = strlen(path);
    const bool ok = !nftw(path, visit, 32, FTW_PHYS | FTW_MOUNT);
    *out = look;
    return ok;
}

/* 消す前に、was を調べたときから変わっていないかを確かめる */
static bool unchanged(const char *path, const Look *was)
{
    Look now;
    return measure(path, &now) && now.sum == was->sum && now.strict == was->strict && !now.locked;
}

/* path の、up だけ上のフォルダに、隠したフォルダ dir を作って開く。in は、その中に置くものの名前。親に書き込める
   ほかのプロセスがフォルダを差し替えても、作ったものを指し続けるように、開いた番号でたどる。できなければ -1 */
static int hide_place(const char *path, int up, char *dir, char *in, size_t n)
{
    struct stat near, far;
    char inner[8192];
    snprintf(dir, n, "%s", path);
    *strrchr(dir, '/') = 0;
    snprintf(inner, sizeof inner, "%s", *dir ? dir : "/");
    const bool known = !stat(*dir ? dir : "/", &near);
    for (char *p; up > 1 && (p = strrchr(dir, '/')); up--) {  /* files だけが別のドライブにあれば、その中に作る */
        *p = 0;
        const char *at = *dir ? dir : "/";
        if (known && !stat(at, &far) && far.st_dev == near.st_dev && same_mount(at, inner)) continue;
        *p = '/';
        break;
    }
    if (strlen(dir) + 20 > n) return -1;
    strcat(dir, "/.sxw-XXXXXX");
    if (!mkdtemp(dir)) return -1;
    struct stat made;
    const bool known_dir = !lstat(dir, &made);  /* 持ち主は比べない。ほかの利用者に見えるドライブもある */
    const int fd = open(dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);  /* cp と rm にも渡す */
    snprintf(in, n, "/proc/self/fd/%d/x", fd);
    if (fd >= 0 && !fstat(fd, &near) && known_dir && near.st_dev == made.st_dev && near.st_ino == made.st_ino && !exists(in)) return fd;
    if (fd >= 0) close(fd);
    rmdir(dir);
    return -1;
}

/* hide_place で作ったものを片付ける。中に残っていれば、フォルダは残る */
static void leave_place(int fd, const char *dir)
{
    const int up = openat(fd, "..", O_PATH | O_DIRECTORY | O_CLOEXEC);  /* 上のフォルダの名前が変わっていても消す */
    close(fd);
    if (up < 0) return;
    unlinkat(up, strrchr(dir, '/') + 1, AT_REMOVEDIR);
    close(up);
}

/* 隠したフォルダ fd のあるフォルダが into なら、それを開き、そこに to の名前で入れるときの場所を out に入れる。時間がかかる間に、
   to のパスから別のフォルダが見えるようになったり、隠したフォルダが動かされたりしても、初めのフォルダに入れるため。開いた番号を
   返す。into でなければ -1 */
static int beside(char *out, size_t n, int fd, const char *to, const Id *into)
{
    Id now;
    const int up = openat(fd, "..", O_PATH | O_DIRECTORY | O_CLOEXEC);
    if (up < 0) return -1;
    if (identify_as(up, "", AT_EMPTY_PATH, &now) && same_id(&now, into) &&
        snprintf(out, n, "/proc/self/fd/%d%s", up, strrchr(to, '/')) < (int)n)
        return up;
    close(up);
    return -1;
}

/* 写す。途中のものが見えたり、その間にできた同じ名前のフォルダに混ざったりしないように、隠したフォルダに写してから入れる */
static bool copy_new(const char *from, const char *to, const Id *into)
{
    char stage[8192], in[8192], end[8192];
    struct stat st;
    const int fd = hide_place(to, 1, stage, in, sizeof stage);
    if (fd < 0) return false;
    const int up = beside(end, sizeof end, fd, to, into);
    bool ok = up >= 0 && perform('c', from, in) && !lstat(in, &st);
    /* 書き込めないフォルダは、別のフォルダへ移せない */
    const bool shut = ok && S_ISDIR(st.st_mode) && (st.st_mode & 0700) != 0700 && !chmod(in, 0700);
    const int made = shut ? open(in, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC) : -1;
    ok = ok && !rename_new(in, end);
    if (made >= 0) {
        if (ok) fchmod(made, st.st_mode & 07777);
        close(made);
    }
    if (!ok && exists(in)) perform('r', in, NULL);
    if (up >= 0) close(up);
    leave_place(fd, stage);
    return ok;
}

/* リースでは調べられなかったファイル */
static struct { dev_t dev; ino_t ino; } *doubt;
static int ndoubt;

/* path か、その下のファイルを、書き込むために開いている自分のプロセスがあるか。別の名前 (ハードリンク) で開いていれば、番号で分かる */
static bool written_by_mine(const char *path)
{
    char real[PATH_MAX], at[PATH_MAX + 64], line[256];
    bool found = false;
    if (!realpath(path, real)) return true;
    const size_t n = strlen(real);
    DIR *procs = opendir("/proc");
    for (struct dirent *p; procs && !found && (p = readdir(procs));) {
        if (!isdigit((unsigned char)*p->d_name)) continue;
        snprintf(at, sizeof at, "/proc/%s/fd", p->d_name);
        DIR *fds = opendir(at);
        for (struct dirent *e; fds && !found && (e = readdir(fds));) {
            char link[PATH_MAX];
            const ssize_t l = readlinkat(dirfd(fds), e->d_name, link, sizeof link - 1);
            if (l <= 0 || *link != '/') continue;
            link[l] = 0;
            bool mine = !strncmp(link, real, n) && (!link[n] || link[n] == '/');
            struct statx x;
            if (!mine && !statx(dirfd(fds), e->d_name, AT_STATX_DONT_SYNC, STATX_INO, &x))
                for (int i = 0; i < ndoubt && !mine; i++)
                    mine = doubt[i].ino == x.stx_ino && doubt[i].dev == makedev(x.stx_dev_major, x.stx_dev_minor);
            if (!mine) continue;
            snprintf(at, sizeof at, "/proc/%s/fdinfo/%s", p->d_name, e->d_name);
            FILE *f = fopen(at, "re");
            unsigned flags = 0;
            while (f && !found && fgets(line, sizeof line, f))
                found = sscanf(line, "flags: %o", &flags) == 1 && (flags & O_ACCMODE) != O_RDONLY;
            if (f) fclose(f);
        }
        if (fds) closedir(fds);
    }
    if (procs) closedir(procs);
    return found;
}

/* 読み取りのリースを取る。取れれば、開いた番号を返す。ほかのプロセスが書き込むために開こうとすると、閉じるまで待たせる。
   取れなければ -1 で、書き込まれているか分からなければ why を 0 以外にする。リースでは調べられないファイルなら 0 */
static int lease(const char *path, const struct stat *st, int *why)
{
    *why = 1;
    if (geteuid() && st->st_uid != geteuid()) return -1;  /* リースのないファイルシステムで、/proc を見ても分からない */
    const int fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return -1;
    if (getenv("SXW_NO_LEASE")) errno = EINVAL;  /* 試験用 */
    else if (!fcntl(fd, F_SETLEASE, F_RDLCK)) return *why = 0, fd;
    const bool usable = errno == EAGAIN || errno == EACCES;  /* リースのないファイルシステムでは EINVAL など */
    struct statfs fs;
    const unsigned long kind = fstatfs(fd, &fs) ? 0 : (unsigned long)fs.f_type & 0xffffffff;
    close(fd);
    /* ネットワークの向こうにあるファイル (NFS、SMB) では、書き込まれていなくても取れない */
    *why = usable && kind != 0x6969 && kind != 0x517b && kind != 0xff534d42 && kind != 0xfe534d42;
    return -1;
}

/* 読み取りのリースは、どのプロセスも書き込むために開いていないファイルにだけ取れる。ほかの利用者のプロセスが
   開いていても分かる。取れるのは、自分のファイルだけ */
static int visit_lease(const char *path, const struct stat *st, int type, struct FTW *ftw)
{
    (void)ftw;
    if (type != FTW_F || !S_ISREG(st->st_mode)) return 0;
    int why;
    const int fd = lease(path, st, &why);
    if (fd >= 0) close(fd);  /* リースも放す */
    if (fd >= 0 || why) return fd < 0;
    void *p = ndoubt % 256 ? doubt : realloc(doubt, (ndoubt + 256) * sizeof *doubt);
    if (!p) return 1;
    doubt = p;
    doubt[ndoubt].dev = st->st_dev;
    doubt[ndoubt++].ino = st->st_ino;
    return 0;
}

/* path か、その下のファイルを、書き込むために開いているプロセスがあるか、それを確かめられないか。隠した後でも、
   開いてあれば書き込める。シンボリックリンクは、それ自体を移すので、指している先は関係ない */
static bool being_written(const char *path)
{
    struct stat st;
    if (lstat(path, &st)) return true;
    if (S_ISLNK(st.st_mode)) return false;
    signal(SIGIO, SIG_IGN);  /* 取ってから放すまでの間に開かれると届く */
    ndoubt = 0;
    return nftw(path, visit_lease, 32, FTW_PHYS | FTW_MOUNT) || (ndoubt && written_by_mine(path));
}

/* 一覧にあるものだけを消す。その後でできたものは消さないので、そのフォルダも残る。替えられたものも消さないように、
   1 つずつ、消す直前に見直す。moving なら、消すまでの間に書き込むために開かれないように、リースを取ってから見直す。
   ハードリンクの片方を消すと、もう片方の ctime も変わるので、ctime は比べない */
static bool remove_listed(bool moving)
{
    bool ok = true, busy = false;
    long long next = 0;
    for (int i = nlisted - 1; i >= 0; i--) {
        const struct stat *was = &listed[i].st;
        const bool dir = S_ISDIR(was->st_mode);
        struct stat st;
        int why = 0;
        const int fd = moving && S_ISREG(was->st_mode) ? lease(listed[i].path, was, &why) : -1;
        /* リースを使えないファイルは、書き込むために開いているプロセスがないかを、消している間も調べ直す。1 つずつ調べると
           数が多いときに終わらないので、調べるのにかかった時間だけ間を空ける */
        if (moving && !busy && fd < 0 && !why && S_ISREG(was->st_mode) && now_ms() >= next) {
            const long long began = now_ms();
            busy = written_by_mine(listed[0].path);
            next = 2 * now_ms() - began;
        }
        /* 開こうとして待っているプロセスがあれば、リースは F_RDLCK ではなくなっている */
        if (why || busy || lstat(listed[i].path, &st) || st.st_dev != was->st_dev || st.st_ino != was->st_ino ||
            (!dir && (st.st_size != was->st_size || memcmp(&st.st_mtim, &was->st_mtim, sizeof st.st_mtim))) ||
            (fd >= 0 && fcntl(fd, F_GETLEASE) != F_RDLCK) ||
            unlinkat(AT_FDCWD, listed[i].path, dir ? AT_REMOVEDIR : 0))
            ok = false;
        if (fd >= 0) close(fd);
    }
    return ok;
}

/* 一緒に貼り付けるものの行き先になっているか */
static bool planned(const char *p)
{
    for (int i = 0; i < ntodo; i++)
        if (todo[i].to && !strcmp(todo[i].to, p)) return true;
    return false;
}

/* dir の中で、まだない名前にした道筋を作る */
static bool fresh(char *out, size_t n, const char *dir, const char *name)
{
    if (!join(out, n, dir, name)) return false;
    const char *dot = strrchr(name, '.');
    if (!dot || dot == name) dot = name + strlen(name);
    for (int i = 2; exists(out) || planned(out); i++) {
        char s[600];
        const int more = snprintf(NULL, 0, " (%d)%s", i, dot);
        int l = dot - name;
        if (i > 9999 || more >= 255) return false;
        /* 番号の分だけ短くして、名前の長さの上限に収める */
        if (l + more > 255) for (l = 255 - more; l > 0 && ((unsigned char)name[l] & 0xc0) == 0x80; l--) {}
        snprintf(s, sizeof s, "%.*s (%d)%s", l, name, i, dot);
        if (!join(out, n, dir, s)) return false;
    }
    return true;
}

static bool stranded;  /* 元の場所に戻せず、隠したフォルダに残したものがある */

/* was を調べたときから中身が変わっていなければ、消す。先に unchanged で確かめておく。調べている間に保存されたものを消さないように、先に隠して、
   ほかのアプリから見えなくしてから調べる。変わっていれば元に戻す。to があれば、消す前に、from をそこへ移す。
   ごみ箱のものなら、info はその記録 */
static bool dispose(const char *path, const char *info, const Look *was, const char *from, const char *to)
{
    char dir[8192], in[8192], back[8192], folder[8192];
    Look now, copy;
    const int fd = mounted_below(path) ? -1 : hide_place(path, info ? 2 : 1, dir, in, sizeof dir);
    if (fd < 0) return false;
    bool ok = !rename_new(path, in);
    if (ok) {
        /* 元のものを調べてから消すまでを短くするために、写したものを先に調べる */
        if (to)
            ok = measure(from, &copy) && copy.shape == was->shape && list_all(in) && !being_written(in) && measure(in, &now) &&
                 now.sum == was->sum && !rename_new(from, to) && remove_listed(true);
        else ok = list_all(in) && measure(in, &now) && now.sum == was->sum && remove_listed(false);
        /* 権限がなくて消せなかったものも、見えるところに戻す。その間に同じ名前のものができていれば、番号を付ける */
        const char *name = strrchr(path, '/');
        snprintf(folder, sizeof folder, "%.*s", name == path ? 1 : (int)(name - path), path);
        struct stat st;
        if (!ok && !lstat(in, &st) && rename_new(in, path)) {
            stranded = true;
            char base[256], note[8192];
            snprintf(base, sizeof base, "%s", name + 1);
            if (info && strlen(base) > 235) {  /* 記録の名前 (後ろに .trashinfo が付く) も、長さの上限に収める */
                int l = 235;
                while (l > 0 && ((unsigned char)base[l] & 0xc0) == 0x80) l--;
                base[l] = 0;
            }
            for (int i = 0; i < 3 && stranded && fresh(back, sizeof back, folder, base); i++) {
                /* 記録の名前もそろえる。元のままだと、後からできたほうの記録になってしまう */
                if (info && (snprintf(note, sizeof note, "%.*s%s.trashinfo", (int)(strrchr(info, '/') + 1 - info), info,
                                      strrchr(back, '/') + 1) >= (int)sizeof note || rename_new(info, note)))
                    break;
                stranded = rename_new(in, back);
                if (info && stranded && rename_new(note, info)) break;
            }
        }
    }
    leave_place(fd, dir);  /* 戻せなかったときは、中に残っている */
    return ok;
}

/* 移す。別のドライブへは、写し終えてから元のものを消す。写している途中のものが見えて、消されたり使われたりしないように、
   隠したフォルダに写してから入れる。写している間に元のものが変わっていれば、消さずにやめる */
static bool move(const Move *m)
{
    char stage[8192], in[8192], end[8192];
    Look before;
    if (!rename_new(m->from, m->to)) return true;
    if (errno != EXDEV || mounted_below(m->from) || !measure(m->from, &before) || before.locked) return false;
    const int fd = hide_place(m->to, m->undo ? 2 : 1, stage, in, sizeof stage);
    if (fd < 0) return false;  /* ごみ箱との間では、files ではなく Trash の中 */
    const char *to = m->into.ino ? end : m->to;
    const int up = m->into.ino ? beside(end, sizeof end, fd, m->to, &m->into) : -1;
    const bool ok = (!m->into.ino || up >= 0) && perform('c', m->from, in) &&
                    unchanged(m->from, &before) && dispose(m->from, m->info, &before, in, to);
    if (exists(in)) perform('r', in, NULL);
    if (up >= 0) close(up);
    leave_place(fd, stage);
    return ok;
}

static void forget(void)
{
    for (int i = 0; i < ntodo; i++) {
        free(todo[i].from);
        free(todo[i].to);
        free(todo[i].info);
        free(todo[i].undo);
    }
    ntodo = 0;
}

/* 途中に %00 があれば、別の名前になってしまうので false */
static bool decode(char *s)
{
    char *d = s;
    for (; *s; s++) {
        unsigned int c;
        if (*s == '%' && isxdigit((unsigned char)s[1]) && isxdigit((unsigned char)s[2]) && sscanf(s + 1, "%2x", &c) == 1) {
            if (!c) return false;
            *d++ = c;
            s += 2;
        } else *d++ = *s;
    }
    *d = 0;
    return true;
}

/* ごみ箱の記録を開く */
static FILE *open_record(const char *info)
{
    struct stat st;
    const int fd = open(info, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);  /* 名前つきパイプなどで止まらないように */
    FILE *f = fd >= 0 && !fstat(fd, &st) && S_ISREG(st.st_mode) ? fdopen(fd, "r") : NULL;
    if (fd >= 0 && !f) close(fd);
    return f;
}

#define DRIVE_KEY "X-SXW-Drive="

/* 記録に、別のドライブから入れたと書いてあれば、そのドライブの場所に、いま何かがつながっているか */
static bool drive_there(const char *info)
{
    char line[16384], up[sizeof line + 4];
    bool there = true;
    FILE *f = open_record(info);
    while (f && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\n")] = 0;
        if (strncmp(line, DRIVE_KEY "/", sizeof DRIVE_KEY)) continue;
        char *at = line + sizeof DRIVE_KEY - 1;
        struct stat st;
        there = decode(at);
        snprintf(up, sizeof up, "%s/..", at);
        if (at[1]) there = there && !stat(at, &st) && !same_mount(at, up);
    }
    if (!f) return false;  /* 確かめられない */
    fclose(f);
    return there;
}

/* todo を順に実行する。op は cp、mv、rm */
/* path が、was のフォルダに入っているか */
static bool in_folder(const char *path, const Id *was)
{
    char dir[8192];
    Id now;
    const char *name = strrchr(path, '/');
    snprintf(dir, sizeof dir, "%.*s", name == path ? 1 : (int)(name - path), path);
    return identify_as(AT_FDCWD, dir, 0, &now) && same_id(&now, was);
}

static void start(const char *op, const char *name)
{
    XFlush(dpy);
    job_name = name;
    job = ntodo ? fork() : 0;
    if (!job && ntodo) {
        close(ConnectionNumber(dpy));
        int bad = 0;
        /* 1 つを消すと、それとハードリンクになっているものの ctime も変わるので、先にすべて確かめる */
        for (int i = 0; *op == 'r' && i < ntodo; i++) todo[i].same = unchanged(todo[i].from, &todo[i].seen);
        for (int i = 0; i < ntodo; i++) {
            /* 名前を決めた後でできたものには、上書きしない。貼り付ける先のドライブが外れていれば、その下の別のフォルダには入れない */
            if (todo[i].to && (exists(todo[i].to) || (under(todo[i].to, here) && !still_here()))) {
                if (todo[i].undo) drop_record(todo[i].undo, &todo[i].record);
                bad = 1;
                continue;
            }
            /* 確かめてから、ほかのアプリが同じ名前の別のものに替えていれば、消したり動かしたりしない */
            if (((*op == 'r' || todo[i].was.ino) && !still(todo[i].from, &todo[i].was)) || (*op == 'r' && !todo[i].same)) {
                if (todo[i].undo) drop_record(todo[i].undo, &todo[i].record);
                bad = 1;
                continue;
            }
            if (todo[i].folder.ino && !in_folder(todo[i].from, &todo[i].folder)) {  /* 前のものを写している間に替わった */
                bad = 1;
                continue;
            }
            struct stat sb;
            if (*op == 'm' && todo[i].info && !drive_there(todo[i].info)) {  /* 前のものを写している間に外れた */
                bad = 1;
                continue;
            }
            const bool ok = *op == 'm' ? move(&todo[i])
                            : *op == 'r' ? dispose(todo[i].from, todo[i].info, &todo[i].seen, NULL, NULL)  /* files ではなく Trash の中で消す */
                            : copy_new(todo[i].from, todo[i].to, &todo[i].into);
            if (ok && todo[i].info) drop_record(todo[i].info, &todo[i].record);
            if (!ok && todo[i].undo && lstat(todo[i].to, &sb) && errno == ENOENT) drop_record(todo[i].undo, &todo[i].record);
            bad |= !ok;
        }
        _exit(bad | stranded << 1);
    }
    const bool failed = job < 0;
    if (failed) {
        job = 0;
        for (int i = 0; i < ntodo; i++)
            if (todo[i].undo) drop_record(todo[i].undo, &todo[i].record);
    }
    forget();
    if (failed) tell("ファイル窓", "%sできない。プログラムを実行できない", name);
}

/* 仕事が終わっていれば後始末をする */
static void reap(void)
{
    int st;
    if (!job || waitpid(job, &st, WNOHANG) != job) return;
    job = 0;
    load();
    redraw();
    if (WIFEXITED(st) && WEXITSTATUS(st) == 3)  /* start の子だけが返す */
        tell("ファイル窓", "%sできないものがあった。元の場所に戻せず、同じ場所の「.sxw-」で始まるフォルダに残した", job_name);
    else if (st) tell("ファイル窓", "%sできないものがあった", job_name);
}

/* ---- クリップボード。ほかのファイルマネージャと同じ書き方をする ---- */

static void put_uri(FILE *f, const char *p)
{
    for (; *p; p++) {
        if (isalnum((unsigned char)*p) || strchr("/-_.~", *p)) fputc(*p, f);
        else fprintf(f, "%%%02X", (unsigned char)*p);
    }
}

/* 切り取ったときのファイルの番号。貼り付けるまでに同じ名前の別のものに替わっていれば、動かさない。
   クリップボードを持つウィンドウに、中身と同じ順で付けておく。最後に、それが入っているフォルダの番号も付ける */
#define IDS "_SXW_FILE_IDS"

static void copy(bool cut, Time t)
{
    char *s = NULL;
    size_t n = 0;
    FILE *f = open_memstream(&s, &n);
    if (!f) return;
    Id *ids = malloc((nitem + 2) * sizeof *ids);
    int nids = 0;
    fprintf(f, "x-special/nautilus-clipboard\n%s\n", cut ? "cut" : "copy");
    for (int i = 0; i < nitem; i++)
        if (item[i].sel) {
            char p[8192];
            if (!join(p, sizeof p, here, item[i].name)) continue;
            if (ids) ids[nids++] = item[i].id;
            fputs("file://", f);
            put_uri(f, p);
            fputc('\n', f);
        }
    if (ids) ids[nids++] = place;
    fclose(f);
    const size_t most = (XExtendedMaxRequestSize(dpy) ? XExtendedMaxRequestSize(dpy) : XMaxRequestSize(dpy)) * 4 - 64;
    if (n > most || nids * sizeof *ids > most) {  /* X サーバーに 1 回で送れる大きさ */
        free(s);
        free(ids);
        tell("ファイル窓", "選んだものが多すぎて%sできない", cut ? "切り取り" : "コピー");
        return;
    }
    app_copy(win, s, t);
    free(s);
    XChangeProperty(dpy, win, XInternAtom(dpy, IDS, False), XA_CARDINAL, 8, PropModeReplace, (unsigned char *)ids,
                    nids * sizeof *ids);
    free(ids);
}

static void paste(Time t)
{
    char *s = app_paste(win, t), *rest = s, *line;
    /* ふつうの文章にファイルの場所が書いてあっても、動かしたりしない */
    line = strsep(&rest, "\n");
    const char *what = line && !strcmp(line, "x-special/nautilus-clipboard") ? strsep(&rest, "\n") : NULL;
    const bool cut = what && !strcmp(what, "cut");
    bool bad = false;
    Atom type;
    int fmt;
    unsigned long nids = 0, left;
    unsigned char *ids = NULL;
    Window from_win = what ? XGetSelectionOwner(dpy, XInternAtom(dpy, "CLIPBOARD", False)) : None;
    trap_errors();
    if (from_win) XGetWindowProperty(dpy, from_win, XInternAtom(dpy, IDS, False), 0, 1 << 22, False, XA_CARDINAL, &type, &fmt,
                                     &nids, &left, &ids);
    untrap_errors();
    /* ほかのアプリも同じプロパティを付けられるので、付属アプリのウィンドウかどうかも調べる */
    bool known = ids && fmt == 8 && session_bundled(from_win);
    Id source = {0};
    if (known && nids >= sizeof source && nids % sizeof source == 0) memcpy(&source, ids + (nids -= sizeof source), sizeof source);
    unsigned long at = 0;
    if (!cut && (!what || strcmp(what, "copy"))) rest = NULL;
    while ((line = strsep(&rest, "\r\n"))) {
        if (strncmp(line, "file:///", 8)) continue;
        const unsigned long k = at++;
        char *from = line + 7, to[8192];
        if (!decode(from)) {
            bad = true;
            continue;
        }
        size_t n = strlen(from);
        while (n > 1 && from[n - 1] == '/') from[--n] = 0;
        char *name = strrchr(from, '/');
        if (!name || !name[1]) continue;
        if (name[1] == '.') {  /* ファイル窓に出ないので、なくなったように見える */
            bad = true;
            continue;
        }
        char parent[8192];
        snprintf(parent, sizeof parent, "%.*s", name == from ? 1 : (int)(name - from), from);
        if (cut && !strcmp(parent, here)) continue;  /* 同じ場所へは動かさない */
        Id now;
        /* いまないものは、確かめる間に別のものができても動かさない。フォルダが替わっていれば、ドライブが外れるなどして、
           同じ名前の別のものが見えている */
        if ((cut && !identify(AT_FDCWD, from, &now)) ||
            (known && source.ino && !in_folder(from, &source))) {
            bad = true;
            continue;
        }
        Move *m = under(here, from) || !strcmp(here, from) ? NULL  /* 自分の中へは入れられない */
                  : fresh(to, sizeof to, here, name + 1) ? plan(from, to, NULL) : NULL;
        if (!m) bad = true;
        Id id = {0};
        if (known && (k + 1) * sizeof id <= nids) memcpy(&id, ids + k * sizeof id, sizeof id);
        if (!id.ino) known = false;  /* ファイル窓が書いたものではない */
        if (cut && !id.ino) id = now;  /* 確かめる間に替えられたものは動かさない */
        if (m) m->into = place;
        if (m && known) m->folder = source;
        if (m && cut) m->was = id;  /* コピーでは、保存し直して別のファイルになっていても、新しいほうを写せばよい */
    }
    /* ファイル窓でコピーしたり切り取ったりしたものではない。文章に同じ書き方があっただけかもしれないので、確かめる */
    if (ntodo && (!known || nids / sizeof(Id) != at)) {
        char q[128];
        snprintf(q, sizeof q, "ほかのアプリで%sした %d 個を、ここに%sする。", cut ? "切り取り" : "コピー", ntodo, cut ? "移動" : "コピー");
        if (app_ask(win, "ファイル窓", q, NULL, (const char *const[]){"実行", "取消", NULL}, redraw)) {
            forget();
            bad = false;
        }
    }
    if (ids) XFree(ids);
    free(s);
    if (ntodo) start(cut ? "mv" : "cp", cut ? "移動" : "コピー");
    if (bad) tell("ファイル窓", "%sできないものがあった。なくなったか、名前が正しくないか、自分の中へ入れようとした", cut ? "移動" : "コピー");
}

/* ---- ごみ箱 ---- */

/* path のあるドライブが、ごみ箱と違えば、つないである場所を at に入れる */
static bool other_drive(const char *path, char at[PATH_MAX])
{
    char dir[8192], files[4096];
    struct stat st;
    const char *name = strrchr(path, '/');
    if (!name || snprintf(dir, sizeof dir, "%.*s", name == path ? 1 : (int)(name - path), path) >= (int)sizeof dir ||
        !realpath(dir, at) || !trash_dir(files, sizeof files, "files", false) || stat(files, &st) || same_mount(at, files))
        return false;
    strcpy(dir, at);
    while (at[1]) {
        char *p = strrchr(at, '/');
        const char c = p[1];
        p[p == at] = 0;
        if (same_mount(at, dir)) continue;
        if (p == at) p[1] = c;
        else *p = '/';
        break;
    }
    return true;
}

/* 記録を先に作って名前を確保し、それから移す */
static bool reserve(const char *path, const char *name, char *to, char *info, size_t n)
{
    char files[4096], infos[4096], s[600];
    if (!trash_dir(files, sizeof files, "files", true) || !trash_dir(infos, sizeof infos, "info", true)) return false;
    for (int i = 1; i < 10000; i++) {
        /* 後ろに番号と .trashinfo を付けても、名前の長さの上限 (255 バイト) に収める。元の名前は記録に書く */
        int l = strlen(name);
        if (l > 235) for (l = 235; l > 0 && ((unsigned char)name[l] & 0xc0) == 0x80; l--) {}
        if (i == 1) snprintf(s, sizeof s, "%.*s", l, name);
        else snprintf(s, sizeof s, "%.*s.%d", l, name, i);
        if (!join(to, n, files, s)) return false;
        size_t len = strlen(s);
        if (len + 11 > sizeof s) return false;
        strcpy(s + len, ".trashinfo");
        if (!join(info, n, infos, s)) return false;
        if (exists(to)) continue;
        int fd = open(info, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (fd < 0 && errno == EEXIST) continue;
        FILE *f = fd < 0 ? NULL : fdopen(fd, "w");
        if (!f) return false;
        char when[32];
        time_t now = time(NULL);
        strftime(when, sizeof when, "%Y-%m-%dT%H:%M:%S", localtime(&now));
        fputs("[Trash Info]\nPath=", f);
        put_uri(f, path);
        fprintf(f, "\nDeletionDate=%s\n", when);
        char at[PATH_MAX];
        if (other_drive(path, at)) {  /* 元に戻すときに、ドライブがつながっているかを確かめる */
            fputs(DRIVE_KEY, f);
            put_uri(f, at);
            fputc('\n', f);
        }
        const bool bad = ferror(f);  /* 途中の書き込みだけが失敗することもある */
        if (!fclose(f) && !bad) return true;
        unlink(info);
        return false;
    }
    return false;
}

static void throw_away(void)
{
    char inside[PATH_MAX] = "", files[4096];
    bool ok = true;
    if (trash_dir(files, sizeof files, "files", true) && realpath(files, inside)) *strrchr(inside, '/') = 0;
    for (int i = 0; i < nitem; i++) {
        char p[8192], to[8192], info[8192];
        if (!item[i].sel || !join(p, sizeof p, here, item[i].name)) continue;
        /* ごみ箱を含むフォルダは、自分の中へ移すことになる。ごみ箱の中のものも、記録と食い違ってしまう */
        if (!still(p, &item[i].id) || (*inside && (under(inside, p) || !strcmp(inside, p) || under(p, inside)))) {
            ok = false;
            continue;
        }
        if (!reserve(p, item[i].name, to, info, sizeof to)) ok = false;
        else if (!rename_new(p, to)) continue;
        else if (errno == EXDEV) {  /* 別のドライブからは、写してから消す */
            Move *m = plan(p, to, NULL);
            if (m) m->undo = strdup(info), m->was = item[i].id, identify(AT_FDCWD, info, &m->record);
        }
        else {
            unlink(info);
            ok = false;
        }
    }
    if (ntodo) start("mv", "移動");
    load();
    redraw();
    if (!ok) tell("ファイル窓", "ごみ箱に入れられないものがあった%s", "");
}

/* 記録にある元の場所。分からなければ false */
static bool origin(const char *name, char *path, size_t n, char *info, size_t ninfo)
{
    char dir[4096], s[600], line[16384];
    if (!trash_dir(dir, sizeof dir, "info", false) ||
        snprintf(s, sizeof s, "%s.trashinfo", name) >= (int)sizeof s || !join(info, ninfo, dir, s))
        return false;
    FILE *f = open_record(info);
    bool ok = false;
    while (f && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\n")] = 0;
        if (!ok && !strncmp(line, "Path=/", 6)) ok = decode(line + 5) && snprintf(path, n, "%s", line + 5) < (int)n;
    }
    if (f) fclose(f);
    return ok && drive_there(info);
}

static void restore(void)
{
    int bad = 0;
    for (int i = 0; i < nitem; i++) {
        char from[8192], to[8192], info[8192];
        if (!item[i].sel || !join(from, sizeof from, here, item[i].name)) continue;
        if (!origin(item[i].name, to, sizeof to, info, sizeof info) || exists(to)) bad++;
        else {
            Move *m = plan(from, to, info);
            if (m) m->was = item[i].id;
        }
    }
    if (ntodo) start("mv", "移動");
    if (bad) tell("ごみ箱", "元に戻せないものがあった。元の場所が分からないか、ドライブがつながっていないか、同じ名前のものがある%s", "");
}

/* 消すものを調べて、todo の seen に入れる。たくさんあると時間がかかるので、子プロセスで調べ、その間も描き直しや
   クリップボードの求めに応じる。Esc か、閉じる求めが来れば、やめて false */
static bool survey(void)
{
    int p[2];
    if (pipe2(p, O_CLOEXEC)) return false;
    XFlush(dpy);
    const pid_t child = fork();
    if (!child) {
        close(ConnectionNumber(dpy));
        signal(SIGPIPE, SIG_DFL);
        for (int i = 0; i < ntodo; i++) {
            Look l;
            if (!measure(todo[i].from, &l)) l.locked = true;
            if (write(p[1], &l, sizeof l) != sizeof l) _exit(1);  /* PIPE_BUF より小さいので、途中で切れない */
        }
        _exit(0);
    }
    close(p[1]);
    int got = 0;
    bool stop = child < 0, resized = false, told = false;
    XEvent close_it = {0}, size = {0};
    const long long began = now_ms();
    while (!stop && got < ntodo) {
        struct pollfd q[2] = {{p[0], POLLIN, 0}, {ConnectionNumber(dpy), POLLIN, 0}};
        XFlush(dpy);
        if (!XPending(dpy)) poll(q, 2, told ? -1 : 300);
        if (q[0].revents) {
            const ssize_t n = read(p[0], &todo[got].seen, sizeof todo[got].seen);
            if (n == sizeof todo[got].seen) got++;
            else if (n >= 0 || errno != EINTR) stop = true;
        }
        if (!told && now_ms() - began >= 300) {
            app_title(win, "ごみ箱 (調べている。Esc でやめる)");
            told = true;
        }
        while (!stop && XPending(dpy)) {
            XEvent e;
            if (!app_event(&e, 0) || app_clipboard(&e)) continue;
            if (e.type == Expose && !e.xexpose.count) redraw();
            if (e.type == ConfigureNotify) size = e, resized = true;
            if (e.type == KeyPress && XLookupKeysym(&e.xkey, 0) == XK_Escape) stop = true;
            if (app_closed(&e)) close_it = e, stop = true;
        }
    }
    close(p[0]);
    if (stop && child > 0) kill(child, SIGKILL);
    while (child > 0 && waitpid(child, NULL, 0) < 0 && errno == EINTR) {}
    if (told) app_title(win, "ごみ箱");
    if (close_it.type) XPutBackEvent(dpy, &close_it);  /* 後で、いつもの処理に渡す */
    if (resized) XPutBackEvent(dpy, &size);
    return !stop;
}

/* ごみ箱の中のものを消す。all なら全部 */
static void erase(bool all)
{
    char s[128];
    int n = 0;
    for (int i = 0; i < nitem; i++) {
        char p[8192], path[8192], info[8192] = "";
        if ((!all && !item[i].sel) || !join(p, sizeof p, here, item[i].name)) continue;
        origin(item[i].name, path, sizeof path, info, sizeof info);
        Move *m = plan(p, NULL, *info ? info : NULL);
        if (m) m->was = item[i].id, n++;
    }
    if (!n) return;
    if (!survey()) {
        forget();
        return;
    }
    snprintf(s, sizeof s, "%d 個を消す。消したものは元に戻せない。", n);
    if (app_ask(win, "ごみ箱", s, NULL, (const char *const[]){"消す", "取消", NULL}, redraw)) {
        forget();
        return;
    }
    start("rm", "消去");
}

/* ---- 名前 ---- */

static const char *bad_name(const char *s)
{
    if (!*s) return "名前がない";
    if (strchr(s, '/')) return "名前に / は使えない";
    if (!strcmp(s, ".") || !strcmp(s, "..")) return "この名前は使えない";
    if (*s == '.') return "「.」で始まる名前のものは、一覧に出せない";
    return strlen(s) > 255 ? "名前が長すぎる" : NULL;
}

/* いまのフォルダの一覧に、ちょうどこの名前があるか */
static bool in_list(const char *name)
{
    bool found = false;
    DIR *d = opendir(here);
    for (struct dirent *e; d && !found && (e = readdir(d));) found = !strcmp(e->d_name, name);
    if (d) closedir(d);
    return found;
}

/* 名前を尋ねて、フォルダを作るか、選んだものの名前を変える */
static void name_it(bool make)
{
    static const char *const buttons[] = {"確認", "取消", NULL};
    Field f;
    char old[512] = "";
    Id id = {0};
    if (!make) {
        for (int i = 0; i < nitem; i++)
            if (item[i].sel) snprintf(old, sizeof old, "%s", item[i].name), id = item[i].id;
    }
    field_set(&f, make ? "新しいフォルダ" : old);
    f.all = true;
    for (;;) {
        if (app_ask(win, make ? "フォルダを作る" : "名前を変える", "名前", &f, buttons, redraw) == 1) return;
        if (!make && !strcmp(f.s, old)) return;
        char from[8192], to[8192];
        const char *why = bad_name(f.s);
        if (!why && (!join(from, sizeof from, here, old) || !join(to, sizeof to, here, f.s))) why = "名前が長すぎる";
        /* FAT では、大文字と小文字だけを変えると、自分が見つかる */
        Id a, b;
        const bool self = !make && !strcasecmp(old, f.s) && identify(AT_FDCWD, from, &a) && identify(AT_FDCWD, to, &b) && same_id(&a, &b) &&
                          !in_list(f.s);  /* どちらの名前もあれば、ハードリンク */
        if (!why && !still_here()) why = "フォルダがなくなったか、別のものに替わった";
        if (!why && !make && !still(from, &id)) why = "選んだものがなくなった";
        if (!why && !self && exists(to)) why = "同じ名前のものがある";
        if (!why && (make ? mkdir(to, 0777) : self ? rename(from, to) : rename_new(from, to))) why = strerror(errno);
        if (!why) break;
        app_tell(win, "ファイル窓", why, redraw);
    }
    load();
    for (int i = 0; i < nitem; i++)
        if (!strcmp(item[i].name, f.s)) select_only(i);
    redraw();
}

static void eject(void)
{
    for (int i = 0; i < nitem; i++)
        if (item[i].sel && item[i].device) {
            if (!still_mounted(&item[i])) {  /* 一覧に出した後で、差し替えられた */
                load();
                redraw();
                return;
            }
            XFlush(dpy);
            job_name = "取り出し";
            job = fork();
            if (!job) {
                close(ConnectionNumber(dpy));
                execlp("udisksctl", "udisksctl", "unmount", "--no-user-interaction", "-b", item[i].device, (char *)NULL);
                _exit(127);
            }
            if (job < 0) {
                job = 0;
                tell("ドライブ", "%s", "取り出しできない。プログラムを実行できない");
            }
            return;
        }
}

/* ---- 操作 ---- */

static const char *title(void) { return here[1] ? strrchr(here, '/') + 1 : "/"; }

static void show_cursor(void)
{
    int r = cursor / columns();
    if (cursor < 0) return;
    if (r < bar.pos) scroll_to(&bar, r);
    if (r >= bar.pos + bar.page) scroll_to(&bar, r - bar.page + 1);
}

static void go_up(void)
{
    char *p = strrchr(here, '/');
    if (kind != DIR_WINDOW || !p || !here[1]) return;
    char from[512];
    snprintf(from, sizeof from, "%s", p + 1);
    if (p == here) p++;
    *p = 0;
    bar.pos = 0;
    cursor = -1;
    for (int i = 0; i < nitem; i++) item[i].sel = false;
    load();
    for (int i = 0; i < nitem; i++)
        if (!strcmp(item[i].name, from)) select_only(i);
    show_cursor();
    app_title(win, title());
}

static void menu(const XEvent *e)
{
    enum { OPEN, UP, RENAME, MKDIR, CUT, COPY, PASTE, TRASH_IT, RESTORE, ERASE, EMPTY, EJECT };
    static const char *const name[] = {"開く", "上のフォルダ", "名前を変える", "フォルダを作る", "切り取り", "コピー",
                                       "貼り付け", "ごみ箱に入れる", "元に戻す", "消す", "ごみ箱を空にする", "取り出す"};
    static const signed char dir_menu[] = {OPEN, UP, -1, CUT, COPY, PASTE, -1, RENAME, MKDIR, TRASH_IT, -2},
                             trash_menu[] = {RESTORE, ERASE, -1, EMPTY, -2}, drive_menu[] = {OPEN, EJECT, -2};
    const signed char *list = kind == DIR_WINDOW ? dir_menu : kind == TRASH_WINDOW ? trash_menu : drive_menu;
    int n = selected();
    bool dev = false;
    for (int i = 0; i < nitem; i++) dev = dev || (item[i].sel && item[i].device && selected() == 1);
    Menu m = {0};
    for (; *list != -2; list++) {
        int a = *list;
        if (a < 0) {
            menu_add(&m, "", ACT_SEPARATOR, NULL);
            continue;
        }
        bool can = a == OPEN ? n : a == UP ? here[1] : a == RENAME ? !job && n == 1 : a == MKDIR ? !trouble
                   : a == PASTE ? !job && !trouble : a == EMPTY ? !job && nitem : a == EJECT ? !job && dev
                   : a == CUT || a == COPY ? n : !job && n;
        menu_add(&m, name[a], can ? ACT_WINDOW : ACT_DISABLED, NULL);
        m.item[m.n - 1].win = a;
    }
    const MenuItem *it = app_menu(&m, e);
    int act = it ? (int)it->win : -1;
    menu_clear(&m);
    Time t = last_time;
    switch (act) {
    case OPEN:
        for (int i = 0; i < nitem; i++)
            if (item[i].sel) open_item(i);
        break;
    case UP: go_up(); break;
    case RENAME: name_it(false); break;
    case MKDIR: name_it(true); break;
    case CUT: case COPY: copy(act == CUT, t); break;
    case PASTE: paste(t); break;
    case TRASH_IT: throw_away(); break;
    case RESTORE: restore(); break;
    case ERASE: erase(false); break;
    case EMPTY: erase(true); break;
    case EJECT: eject(); break;
    }
    redraw();
}

static void key(const XEvent *e)
{
    KeySym k = XLookupKeysym((XKeyEvent *)&e->xkey, 0);
    int cols = columns(), by = 0;
    if (e->xkey.state & ControlMask) {
        if (k == XK_a)
            for (int i = 0; i < nitem; i++) item[i].sel = true;
        if (kind == DIR_WINDOW && selected() && (k == XK_c || k == XK_x)) copy(k == XK_x, e->xkey.time);
        if (kind == DIR_WINDOW && !job && k == XK_v) paste(e->xkey.time);
        redraw();
        return;
    }
    switch (k) {
    case XK_Left: by = -1; break;
    case XK_Right: by = 1; break;
    case XK_Up: by = -cols; break;
    case XK_Down: by = cols; break;
    case XK_Page_Up: by = -cols * bar.page; break;
    case XK_Page_Down: by = cols * bar.page; break;
    case XK_Home: by = -nitem; break;
    case XK_End: by = nitem; break;
    case XK_BackSpace: go_up(); break;
    case XK_F2:
        if (kind == DIR_WINDOW && !job && selected() == 1) name_it(false);
        break;
    case XK_Delete:
        if (job || !selected()) break;
        if (kind == DIR_WINDOW) throw_away();
        if (kind == TRASH_WINDOW) erase(false);
        break;
    case XK_Return: case XK_KP_Enter:
        for (int i = 0; i < nitem; i++)
            if (item[i].sel) open_item(i);
        break;
    }
    if (by && nitem) {
        int to = cursor >= 0 ? cursor + by : k == XK_End ? nitem - 1 : 0;
        select_only(to < 0 ? 0 : to >= nitem ? nitem - 1 : to);
        show_cursor();
    }
    redraw();
}

static int run(const char *name, const char *caption)
{
    win = app_window(name, caption, cw, ch, APP_NORMAL);
    app_resizable(win, 260, 150);
    types_changed();
    load();
    XMapWindow(dpy, win);
    Time pressed = 0;
    int last = -1;
    long long next = now_ms() + 1000;
    bool leaving = false;  /* 仕事が終わるまで、隠れて待つ。失敗していれば知らせる */
    while (!leaving || job) {
        XEvent e;
        int wait = scroll_wait(&bar);
        long long rest = next - now_ms();
        if (rest < 0) rest = 0;
        bool got = app_event(&e, wait >= 0 && wait < rest ? wait : rest);
        if (scroll_repeat(&bar)) redraw();
        if (now_ms() >= next) {  /* ほかで変わっていないかを調べる */
            next = now_ms() + (job ? 200 : 1000);
            reap();
            if (leaving && !job) break;
            if (types_changed()) redraw();
            if (!job && changed()) {
                load();
                redraw();
            }
        }
        if (!got || app_clipboard(&e)) continue;
        if (leaving) continue;
        if (app_closed(&e) || (e.type == KeyPress && XLookupKeysym(&e.xkey, 0) == XK_Escape)) {
            if (!job) break;
            leaving = true;
            XWithdrawWindow(dpy, win, DefaultScreen(dpy));
            continue;
        }
        if (scroll_event(&bar, &e)) {
            redraw();
            continue;
        }
        if (e.type == Expose && !e.xexpose.count) redraw();
        if (e.type == ConfigureNotify || e.type == ClientMessage) {  /* ダイアログの間に変わった大きさも見る */
            XWindowAttributes a;
            XGetWindowAttributes(dpy, win, &a);
            if (a.width / scale != cw || a.height / scale != ch) {
                cw = a.width / scale;
                ch = a.height / scale;
                layout();
                redraw();
            }
        }
        if (e.type == KeyPress) {
            key(&e);
            next = now_ms() + 100;
        }
        if (e.type == ButtonRelease && e.xbutton.button == Button1 && back_down) {
            back_down = false;
            if (app_in(&back, e.xbutton.x, e.xbutton.y)) go_up();
            redraw();
        }
        if (e.type != ButtonPress) continue;
        int i = at(e.xbutton.x, e.xbutton.y);
        if (e.xbutton.button == Button1) {
            if (kind == DIR_WINDOW && app_in(&back, e.xbutton.x, e.xbutton.y)) back_down = true;
            else if (i >= 0 && e.xbutton.state & ControlMask) item[i].sel = !item[i].sel, cursor = i;
            else if (i >= 0 && i == last && item[i].sel && (uint32_t)(e.xbutton.time - pressed) < DOUBLE_MS) {
                open_item(i);
                i = -1;
            } else select_only(i);
            last = i;
            pressed = e.xbutton.time;
            redraw();
        }
        if (e.xbutton.button == Button3) {
            if (i < 0 || !item[i].sel) select_only(i);
            redraw();
            menu(&e);
            next = now_ms() + 100;
            last = -1;
        }
    }
    XCloseDisplay(dpy);
    return 0;
}

int files_main(const char *path)
{
    const char *home = getenv("HOME");
    char *p = realpath(path ? path : home ? home : "/", NULL);
    if (!p || strlen(p) >= sizeof here) {
        fprintf(stderr, "s-x-window: %s を開けない: %s\n", path ? path : "ホーム", strerror(errno));
        return 1;
    }
    strcpy(here, p);
    free(p);
    kind = DIR_WINDOW;
    return run("files", title());
}

int trash_main(void)
{
    kind = TRASH_WINDOW;
    if (!trash_dir(here, sizeof here, "files", false) && errno != ENOTDIR) return 1;  /* リンクなら、そのことを出す */
    return run("trash", "ごみ箱");
}

int drives_main(void)
{
    kind = DRIVE_WINDOW;
    return run("drives", "ドライブトレイ");
}
