/* 文書編集 */
#define _GNU_SOURCE
#include "sxw.h"
#include <X11/keysym.h>
#include <errno.h>
#include <fcntl.h>
#include <iconv.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>

#define HEAD 23
#define PITCH 14
#define MARGIN 6
#define LIMIT (4 << 20)   /* 開けるファイルの大きさ */

static Window win;
static int cw = 568, ch = 233;
static char path[4096];
static char *buf;              /* 文書 (UTF-8)。末尾に 0 を足してある */
static size_t len, cap;
static size_t cur, mark;       /* カーソルと、選択範囲のもう一方の端 */
static int want_x = -1;        /* 上下に動くときに保つ位置 */
static bool dirty, crlf;
static int doc, copied_doc = -1;  /* 開いた文書の番号と、切り取ったときのもの */
static bool mixed;             /* LF と CR+LF が混ざっている */
static const char *code = "UTF-8";
static struct stat stamp;      /* 開いたときか、保存した後の様子 */
static bool on_disk;

static size_t *line;           /* 折り返した各行の先頭 */
static int nline, line_cap;
static Scroll bar;
static char message[256];
static char looking[1024];     /* 探している文字列 */

typedef struct { size_t at, nold, nnew; char *old, *new; size_t cur; bool join; } Edit;
static Edit *hist;
static int nhist, now, saved_at;  /* now: 取り消していない編集の数 */

enum { SAVE, SAVE_AS, OPEN, UNDO, FIND };
static struct { Rect r; const char *label; } button[] = {
    {{6, 2, 34, 18}, "保存"}, {{42, 2, 58, 18}, "別名保存"}, {{102, 2, 34, 18}, "開く"},
    {{138, 2, 34, 18}, "取消"}, {{174, 2, 34, 18}, "検索"},
};
#define NBUTTONS (int)(sizeof button / sizeof *button)
static int held = -1, down = -1;

static void redraw(void);

/* ---- 行 ---- */

static int line_of(size_t at)
{
    int lo = 0, hi = nline;
    while (hi - lo > 1) {
        int m = (lo + hi) / 2;
        if (line[m] <= at) lo = m;
        else hi = m;
    }
    return lo;
}

static bool room(int n)
{
    if (n <= line_cap) return true;
    int c = n < 512 ? 1024 : n * 2;
    size_t *p = realloc(line, c * sizeof *p);
    if (!p) return false;
    line = p;
    line_cap = c;
    return true;
}

/* 文書の at からの nold バイトが n バイトに替わった後の、行の先頭を求める。変わった段落だけを調べ、続きはずらす */
static void layout_changed(size_t at, size_t nold, size_t n)
{
    int k = nline ? line_of(at) : 0;
    while (k && buf[line[k] - 1] != '\n') k--;
    int from = nline ? line_of(at + nold) + 1 : 0, rest = nline - from, t = 0;
    size_t *tail = malloc((rest + 1) * sizeof *tail), p = k ? line[k] : 0;
    if (tail && rest) memcpy(tail, line + from, rest * sizeof *tail);
    for (nline = k; room(nline + 1);) {
        line[nline++] = p;
        if (p >= len) break;
        size_t next = app_wrap(buf + p, buf + len, cw - 18 - 2 * MARGIN) - buf;
        if (next >= len && buf[len - 1] != '\n') break;
        p = next;
        if (!tail || p < at + n || buf[p - 1] != '\n') continue;
        while (t < rest && tail[t] - nold + n < p) t++;
        if (t == rest || tail[t] - nold + n != p || !room(nline + rest - t)) continue;
        for (; t < rest; t++) line[nline++] = tail[t] - nold + n;
        break;
    }
    free(tail);
    bar.r = (Rect){cw - 18, HEAD, SCROLL_W, ch - HEAD - 2};
    bar.total = nline;
    bar.page = (ch - HEAD - 6) / PITCH;
    if (bar.page < 1) bar.page = 1;
    scroll_to(&bar, bar.pos);
}

static void layout(void)
{
    nline = 0;
    layout_changed(0, 0, len);
}

static size_t line_end(int i) { return i + 1 < nline ? line[i + 1] : len; }

/* from から to までの幅。from は行の先頭 */
static int width(size_t from, size_t to)
{
    int x = 0;
    for (const char *p = buf + from; p < buf + to;) {
        const char *q = p;
        int w = text_next(&q);
        if (*p == '\n') break;
        x += *p == '\t' ? 48 - x % 48 : w;
        p = q;
    }
    return x;
}

/* i 行目の、左から x のところにある文字の位置 */
static size_t at_x(int i, int x)
{
    const char *p = buf + line[i], *end = buf + line_end(i);
    int at = 0;
    while (p < end && *p != '\n') {
        const char *q = p;
        int w = text_next(&q);
        if (*p == '\t') w = 48 - at % 48;
        if (x < at + (w + 1) / 2) break;
        if (q >= end && i + 1 < nline) break;  /* 折り返した行の終わりは、次の行の先頭と同じ位置になる */
        at += w;
        p = q;
    }
    return p - buf;
}

static size_t back(size_t i)
{
    if (!i) return 0;
    do i--;
    while (i && (buf[i] & 0xc0) == 0x80);
    return i;
}

static size_t forth(size_t i)
{
    if (i >= len) return len;
    do i++;
    while (i < len && (buf[i] & 0xc0) == 0x80);
    return i;
}

static void show_cursor(void)
{
    int i = line_of(cur);
    if (i < bar.pos) scroll_to(&bar, i);
    if (i >= bar.pos + bar.page) scroll_to(&bar, i - bar.page + 1);
}

/* ---- 編集 ---- */

static bool replace_raw(size_t at, size_t nold, const char *s, size_t n)
{
    if (len - nold + n + 1 > cap) {
        size_t c = (len - nold + n + 1) * 2;
        char *p = realloc(buf, c);
        if (!p) return false;
        buf = p;
        cap = c;
    }
    memmove(buf + at + n, buf + at + nold, len - at - nold);
    memcpy(buf + at, s, n);
    len = len - nold + n;
    buf[len] = 0;
    return true;
}

static void forget_from(int i)
{
    for (int j = i; j < nhist; j++) {
        free(hist[j].old);
        free(hist[j].new);
    }
    nhist = i;
}

/* at からの nold バイトを s に替える */
static void change(size_t at, size_t nold, const char *s, size_t n)
{
    if (!nold && !n) return;
    /* 大きさの上限は、保存するときの文字コードで決まり、保存するときに調べる。ここでは、UTF-8 に直して増える分まで認める */
    if (n > nold && len - nold + n > (strcmp(code, "UTF-8") ? 3 * LIMIT : LIMIT)) {
        snprintf(message, sizeof message, "これ以上は入らない");
        return;
    }
    /* 続けて打った文字は、まとめて取り消せるようにする */
    Edit *e = now ? &hist[now - 1] : NULL;
    bool joined = e && now == nhist && now != saved_at && e->join && !nold && !e->nold && n < 16 && *s != '\n' &&
                  e->at + e->nnew == at;
    if (joined) {
        char *p = realloc(e->new, e->nnew + n);
        if (!p) return;
        memcpy(p + e->nnew, s, n);
        e->new = p;
        e->nnew += n;
    } else {
        forget_from(now);
        if (saved_at > now) saved_at = -1;  /* 保存したときの状態には、もう戻れない */
        Edit *p = realloc(hist, (nhist + 1) * sizeof *p);
        if (!p) return;
        hist = p;
        Edit x = {at, nold, n, malloc(nold + 1), malloc(n + 1), cur, !nold && n < 16 && *s != '\n'};
        if (!x.old || !x.new) {
            free(x.old);
            free(x.new);
            return;
        }
        memcpy(x.old, buf + at, nold);
        memcpy(x.new, s, n);
        hist[nhist++] = x;
        now = nhist;
    }
    if (!replace_raw(at, nold, s, n)) {  /* 履歴と文書が食い違うので、履歴を捨てる */
        forget_from(now = 0);
        saved_at = -1;
        snprintf(message, sizeof message, "メモリが足りない");
        return;
    }
    cur = mark = at + n;
    want_x = -1;
    dirty = now != saved_at;
    layout_changed(at, nold, n);
    show_cursor();
}

static void undo(bool redo)
{
    if (redo ? now >= nhist : !now) return;
    Edit *e = &hist[redo ? now++ : --now];
    if (!(redo ? replace_raw(e->at, e->nold, e->new, e->nnew) : replace_raw(e->at, e->nnew, e->old, e->nold))) {
        now += redo ? -1 : 1;
        snprintf(message, sizeof message, "メモリが足りない");
        return;
    }
    cur = mark = redo ? e->at + e->nnew : e->cur;
    if (cur > len) cur = mark = len;
    dirty = now != saved_at;
    layout_changed(e->at, redo ? e->nold : e->nnew, redo ? e->nnew : e->nold);
    show_cursor();
}

static size_t sel_from(void) { return cur < mark ? cur : mark; }
static size_t sel_len(void) { return cur < mark ? mark - cur : cur - mark; }

static void type(const char *s, size_t n) { change(sel_from(), sel_len(), s, n); }

static void copy(Time t)
{
    size_t n = sel_len();
    char *s = n ? strndup(buf + sel_from(), n) : NULL;
    if (s) app_copy(win, s, t), copied_doc = doc;
    free(s);
}

static char *recode(const char *to, const char *from, const char *s, size_t n, size_t *out);

static void paste(Time t)
{
    /* 同じ文書で切り取ったものは、そのまま戻す。別の文書では、改行の扱いが違うことがある */
    const bool own = copied_doc == doc && XGetSelectionOwner(dpy, XInternAtom(dpy, "CLIPBOARD", False)) == win;
    char *s = app_paste(win, t);
    if (!s) return;
    size_t m;
    char *ok = recode("UTF-8", "UTF-8", s, strlen(s), &m);
    if (!ok) {  /* 正しくない UTF-8 を入れて保存すると、次に開けない */
        free(s);
        app_tell(win, "文書編集", "貼り付けられない。文字コードが正しくない", redraw);
        return;
    }
    free(ok);
    size_t n = 0;  /* 改行を \n に揃える。混ざっている文書では、切り取ったものをそのまま戻せるように変えない */
    if (own || (mixed && !crlf)) n = strlen(s);
    else for (char *p = s; *p; p++) {
        if (*p == '\r' && p[1] == '\n') continue;
        s[n++] = *p == '\r' && !mixed ? '\n' : *p;
    }
    type(s, n);
    free(s);
}

/* ---- ファイル ---- */

/* from の文字コードから to へ直す。直せなければ NULL */
static char *recode(const char *to, const char *from, const char *s, size_t n, size_t *out)
{
    iconv_t cd = iconv_open(to, from);
    size_t room = n * 4 + 16, left = room;
    char *r = cd == (iconv_t)-1 ? NULL : malloc(room + 1), *q = r, *p = (char *)s;
    bool ok = r && iconv(cd, &p, &n, &q, &left) == 0 && !n && iconv(cd, NULL, NULL, &q, &left) != (size_t)-1;
    if (cd != (iconv_t)-1) iconv_close(cd);
    if (!ok) {
        free(r);
        return NULL;
    }
    *out = room - left;
    r[*out] = 0;
    return r;
}

static const char *base(void)
{
    const char *p = strrchr(path, '/');
    return p ? p + 1 : *path ? path : "無題";
}

static void set_title(void)
{
    char s[512];
    snprintf(s, sizeof s, "文書編集 %.400s", base());
    app_title(win, s);
}

static void redraw(void);

/* s の from からの 8 文字までを out に入れる。改行で終わる */
static void sample(char *out, const char *s, size_t from)
{
    int n = 0;
    for (const char *p = s + from; (unsigned char)*p >= 0x20; p++) {
        if (((unsigned char)*p & 0xc0) != 0x80 && n++ == 8) break;
        *out++ = *p;
    }
    *out = 0;
}

/* name を読む。ないファイルなら、空の文書にする。読めなければ理由を返す */
static const char *load(const char *name)
{
    static char why[256];
    char *data = NULL, *text = NULL;
    size_t n = 0;
    struct stat st = {0};
    bool there = true;
    const char *found = "UTF-8";
    int fd = open(name, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0 && errno != ENOENT) return strerror(errno);
    if (fd < 0) there = false;
    else {
        if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size > LIMIT) {
            close(fd);
            return S_ISREG(st.st_mode) ? "4 M バイトを超えるファイルは開けない" : "ふつうのファイルではない";
        }
        if (!(data = malloc(st.st_size + 1))) {
            close(fd);
            return "メモリが足りない";
        }
        while (n < (size_t)st.st_size) {
            ssize_t r = read(fd, data + n, st.st_size - n);
            if (r < 0 && errno == EINTR) continue;
            if (r < 0) {
                snprintf(why, sizeof why, "%s", strerror(errno));
                close(fd);
                free(data);
                return why;
            }
            if (!r) break;
            n += r;
        }
        close(fd);
    }
    if (!data && !(data = malloc(1))) return "メモリが足りない";
    if (memchr(data, 0, n)) {
        free(data);
        return "文書ではない";
    }
    static const char *const codes[] = {"UTF-8", "EUC-JP", "CP932"};
    size_t m = 0;
    for (int i = 0; i < 3 && !text; i++)
        if ((text = recode("UTF-8", found = codes[i], data, n, &m))) break;
    size_t also = 0, same = 0;
    char *other = text && !strcmp(found, "EUC-JP") ? recode("UTF-8", "CP932", data, n, &also) : NULL;
    if (other && strcmp(text, other)) {  /* どちらでも読める。読んだ結果を見せて、選んでもらう */
        char q[300], a[40], b[40];
        while (text[same] == other[same]) same++;
        while (same && ((unsigned char)text[same] & 0xc0) == 0x80) same--;
        sample(a, text, same);
        sample(b, other, same);
        snprintf(q, sizeof q, "文字コードが 2 通りに読める。EUC-JP なら「%s」、シフト JIS なら「%s」。どちらで開くか。", a, b);
        const int r = app_ask(win, "文書編集", q, NULL, (const char *const[]){"EUC-JP", "シフト JIS", "取消", NULL}, redraw);
        if (r == 1) {
            char *t = text;
            text = other;
            other = t;
            m = also;
            found = "CP932";
        } else if (r) {
            free(text);
            free(other);
            free(data);
            return NULL;
        }
    }
    free(other);
    free(data);
    if (!text) return "文字コードが UTF-8、EUC-JP、シフト JIS のどれでもない";
    size_t lf = 0, both = 0;  /* 混ざっていれば、\r を文字として残し、触っていない行を変えない */
    for (size_t i = 0; i < m; i++)
        if (text[i] == '\n') lf++, both += i && text[i - 1] == '\r';
    crlf = lf && both == lf;
    mixed = !crlf && memchr(text, '\r', m);
    if (crlf) {
        size_t j = 0;
        for (size_t i = 0; i < m; i++)
            if (text[i] != '\r' || text[i + 1] != '\n') text[j++] = text[i];
        text[m = j] = 0;
        mixed = memchr(text, '\r', m);  /* 改行ではない \r もある */
    }
    doc++;
    forget_from(0);
    now = saved_at = 0;
    free(buf);
    buf = text;
    len = m;
    cap = m + 1;
    code = found;
    cur = mark = 0;
    want_x = -1;
    dirty = false;
    on_disk = there;
    stamp = st;
    snprintf(path, sizeof path, "%s", name);
    bar.pos = 0;
    layout();
    set_title();
    snprintf(message, sizeof message, "%s", there ? strcmp(code, "UTF-8") ? code : "" : "新しい文書");
    return NULL;
}

static bool put(int fd, const char *s, size_t n)
{
    while (n) {
        ssize_t w = write(fd, s, n);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return false;
        s += w;
        n -= w;
    }
    return !fsync(fd);
}

/* from の ACL を fd にも付ける。from になければ、フォルダから受け継いだものを消す。ACL があると、モードのグループの分は、
   ほかの利用者に許す範囲の上限になるので、モードだけを写すと読める人が増えることがある */
static bool copy_acl(const char *from, int fd)
{
    static const char name[] = "system.posix_acl_access";
    static char acl[65536];
    const ssize_t n = getxattr(from, name, acl, sizeof acl);
    if (n >= 0) return !fsetxattr(fd, name, acl, n, 0);
    if (errno != ENODATA && errno != EOPNOTSUPP) return false;
    return !fremovexattr(fd, name) || errno == ENODATA || errno == EOPNOTSUPP;
}

/* was のときから、ほかのアプリが書き換えたか。更新日時を元に合わせて置き換えたものは、番号と ctime で分かる */
static bool replaced(const struct stat *st, const struct stat *was)
{
    return st->st_dev != was->st_dev || st->st_ino != was->st_ino || st->st_size != was->st_size ||
           memcmp(&st->st_mtim, &was->st_mtim, sizeof st->st_mtim) || memcmp(&st->st_ctim, &was->st_ctim, sizeof st->st_ctim);
}

/* name がまだない場所を指すリンクなら、たどった先を out に入れる。リンクでなければ、そのまま入れる */
static bool follow(char *out, size_t n, const char *name)
{
    char to[sizeof path], next[2 * sizeof path];
    struct stat st;
    if (snprintf(out, n, "%s", name) >= (int)n) return false;
    for (int i = 0; !lstat(out, &st) && S_ISLNK(st.st_mode); i++) {
        const ssize_t l = readlink(out, to, sizeof to - 1);
        if (l <= 0 || i > 40) return errno = ELOOP, false;
        to[l] = 0;
        const char *slash = strrchr(out, '/');
        if (*to == '/' || !slash) snprintf(next, sizeof next, "%s", to);
        else snprintf(next, sizeof next, "%.*s/%s", (int)(slash - out), out, to);
        if (snprintf(out, n, "%s", next) >= (int)n) return errno = ENAMETOOLONG, false;
    }
    return true;
}

/* 新しい文書を name に作る。途中で異常終了しても書きかけのものが残らないように、書き終えてから名前を付ける。読める人は、
   umask かフォルダの既定の ACL で決まる。名前のないファイルを作れない場所なら、*able を false にする */
static bool create(const char *name, const char *data, size_t n, bool *able, struct stat *made)
{
    char dir[sizeof path], self[64];
    const char *slash = strrchr(name, '/');
    snprintf(dir, sizeof dir, "%.*s", slash == name ? 1 : slash ? (int)(slash - name) : 1, slash ? name : ".");
    /* フォルダは 1 回だけ開く。書いている間に同じ場所が別のフォルダに替わると、前のフォルダの ACL のまま、新しいほうに入ってしまう */
    const int at = getenv("SXW_NO_TMPFILE") ? -1 : open(dir, O_PATH | O_DIRECTORY | O_CLOEXEC);  /* 環境変数は試験用 */
    const int fd = at < 0 ? -1 : openat(at, ".", O_TMPFILE | O_WRONLY | O_CLOEXEC, 0666);
    *able = fd >= 0;
    if (fd < 0) {
        if (at >= 0) close(at);
        return false;
    }
    snprintf(self, sizeof self, "/proc/self/fd/%d", fd);
    bool ok = put(fd, data, n) && !fstat(fd, made);
    if (ok && linkat(AT_FDCWD, self, at, slash ? slash + 1 : name, AT_SYMLINK_FOLLOW)) {
        ok = false;
        *able = errno != EPERM && errno != EOPNOTSUPP && errno != EXDEV && errno != EMLINK;  /* ハードリンクを作れない場所 */
    }
    const int e = errno;
    close(fd);
    close(at);
    errno = e;
    return ok;
}

/* 書き終えてから名前を替える。できない場所では、直接書く。was は、上書きしてよいかを確かめたときの様子。なかったなら NULL */
static const char *write_to(const char *name, const struct stat *was)
{
    static const char late[] = "確かめている間に、ほかのアプリがこのファイルを書き換えた。もう一度保存すると、上書きするかを尋ねる";
    static char why[256];
    size_t n = len, extra = 0;
    char *data = buf, *made = NULL, *coded = NULL;
    if (crlf) {
        for (size_t i = 0; i < len; i++) extra += buf[i] == '\n';
        if (!(made = malloc(len + extra + 1))) return "メモリが足りない";
        n = 0;
        for (size_t i = 0; i < len; i++) {
            if (buf[i] == '\n') made[n++] = '\r';
            made[n++] = buf[i];
        }
        data = made;
    }
    if (strcmp(code, "UTF-8")) {
        coded = recode(code, "UTF-8", data, n, &n);
        if (!coded) {
            free(made);
            snprintf(why, sizeof why, "%s で表せない文字がある。別名保存なら、UTF-8 で保存する", code);
            return why;
        }
        data = coded;
    }
    if (n > LIMIT) {  /* 改行と文字コードを元に戻すと、開いたときより大きくなることがある */
        free(made);
        free(coded);
        return "4 M バイトを超えるので、保存できない。保存しても開けなくなる";
    }
    char *real = realpath(name, NULL);  /* リンクは、指している先を書き換える */
    const char *to = real ? real : name;
    char tmp[4200];
    struct stat st, mine = {0};  /* mine は、書いたファイル */
    bool had = !stat(to, &st), ok = false;
    if (had && !S_ISREG(st.st_mode)) {  /* 名前つきパイプやデバイスを、ファイルに置き換えない */
        free(real);
        free(made);
        free(coded);
        return "ふつうのファイルではないので、保存できない";
    }
    if (had != !!was || (had && replaced(&st, was))) {
        free(real);
        free(made);
        free(coded);
        return late;
    }
    /* 元の名前が長くても作れるように、短い名前にする */
    const char *slash = strrchr(to, '/');
    if (slash) snprintf(tmp, sizeof tmp, "%.*s/.sxw-XXXXXX", (int)(slash - to), to);
    else snprintf(tmp, sizeof tmp, ".sxw-XXXXXX");
    const bool replace = had && st.st_nlink == 1 && st.st_uid == getuid();
    int fd = replace ? mkostemp(tmp, O_CLOEXEC) : -1;
    bool direct = !replace || (fd < 0 && (errno == EACCES || errno == EPERM));  /* 途中で失敗すると元の文書が壊れるので、ほかの理由では直接書かない */
    if (fd >= 0) {
        ok = put(fd, data, n);
        struct stat made_as;  /* フォルダに setgid があると、フォルダのグループになっている */
        if (ok && (fstat(fd, &made_as) || (made_as.st_gid != st.st_gid && fchown(fd, -1, st.st_gid)))) ok = false;
        if (ok && !copy_acl(to, fd)) ok = false, errno = EPERM;  /* 直接書けば、元のまま残る */
        if (ok && fchmod(fd, st.st_mode & 07777)) ok = false;
        if (ok) mine = made_as;
        int e = errno;
        if (close(fd)) ok = false;
        struct stat last;
        if (ok && (stat(to, &last) || replaced(&last, was))) {  /* 書いている間に替わった */
            unlink(tmp);
            free(real);
            free(made);
            free(coded);
            return late;
        }
        if (ok && rename(tmp, to)) ok = false, e = errno;
        if (!ok) unlink(tmp);
        errno = e;
        direct = !ok && e == EPERM;
    }
    if (direct) {
        /* 新しい文書は、その間にほかのアプリが作ったものには上書きしない。まだない場所を指しているリンクなら、その場所に作る */
        char end[sizeof path];
        struct stat last;
        const bool where = had || follow(end, sizeof end, to);
        bool done = false;
        if (!had && where) ok = create(end, data, n, &done, &mine);
        fd = done || !where ? -1
             : had ? open(to, O_WRONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW)
             : open(end, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0666);
        const bool made_new = fd >= 0 && !had;
        if (had && fd >= 0 && (fstat(fd, &last) || !S_ISREG(last.st_mode) || replaced(&last, was))) {  /* 開くまでの間に替わった */
            close(fd);
            free(real);
            free(made);
            free(coded);
            return late;
        }
        if (!done) ok = fd >= 0 && put(fd, data, n) && !ftruncate(fd, n) && !fstat(fd, &mine);
        int e = errno;
        if (fd >= 0 && close(fd)) ok = false;
        else errno = e;
        if (!ok && made_new) {  /* 途中までのものを残さない */
            e = errno;
            unlink(end);
            errno = e;
        }
    }
    if (!ok) snprintf(why, sizeof why, "保存できない: %s", strerror(errno));
    /* 保存している間に、同じ場所が別のファイルになっていれば、次に保存するときに尋ねる */
    if (ok) stamp = !stat(to, &st) && st.st_dev == mine.st_dev && st.st_ino == mine.st_ino ? st : (struct stat){0};
    free(real);
    free(made);
    free(coded);
    return ok ? NULL : why;
}

static bool absolute(char *out, size_t n, const char *s)
{
    const char *home = getenv("HOME");
    char *cwd = NULL;
    int r;
    if (*s == '~' && (s[1] == '/' || !s[1]) && home) r = snprintf(out, n, "%s%s", home, s + 1);
    else if (*s == '/') r = snprintf(out, n, "%s", s);
    else {
        cwd = getcwd(NULL, 0);
        r = snprintf(out, n, "%s/%s", cwd ? cwd : "", s);
    }
    free(cwd);
    return r >= 0 && (size_t)r < n;
}

/* 保存できたら true */
static bool save(bool as)
{
    static const char *const ok[] = {"確認", "取消", NULL}, *const over[] = {"上書き", "取消", NULL};
    char to[sizeof path];
    struct stat st;  /* 尋ねる前の様子。尋ねている間に書き換えられたら、保存しない */
    bool there;
    if (as || !*path) {
        Field f;
        const char *home = getenv("HOME");
        char first[sizeof path];
        snprintf(first, sizeof first, "%s", *path ? path : home ? home : "");
        if (!*path && strlen(first) + 16 < sizeof first) strcat(first, "/無題.txt");
        field_set(&f, first);
        if (app_ask(win, "別名保存", "保存する場所と名前", &f, ok, redraw) || !*f.s) return false;
        if (!absolute(to, sizeof to, f.s)) return false;
        there = !stat(to, &st);
        if (strcmp(to, path) && there &&
            app_ask(win, "別名保存", "同じ名前のファイルがある。上書きするか。", NULL, over, redraw))
            return false;
    } else {
        strcpy(to, path);
        there = !stat(to, &st);
    }
    if (there && !strcmp(to, path) &&
        (!on_disk || replaced(&st, &stamp)) &&
        app_ask(win, "保存", "開いた後で、ほかのアプリがこのファイルを書き換えている。上書きするか。", NULL, over, redraw))
        return false;
    if (there && access(to, W_OK) && errno == EACCES &&  /* フォルダに書ければ、置き換えられてしまう */
        app_ask(win, "保存", "書き込みが禁止されているファイル。上書きするか。", NULL, over, redraw))
        return false;
    const char *was = code;
    if (as && strcmp(to, path)) code = "UTF-8";
    const char *why = write_to(to, there ? &st : NULL);
    if (why) {
        code = was;
        app_tell(win, "文書編集", why, redraw);
        return false;
    }
    strcpy(path, to);
    on_disk = true;
    saved_at = now;
    dirty = false;
    set_title();
    snprintf(message, sizeof message, "保存した");
    return true;
}

/* 変えたところを捨ててよいか。よければ true */
static bool may_leave(void)
{
    if (!dirty) return true;
    char s[600];
    snprintf(s, sizeof s, "「%.400s」は保存していない。", base());
    int r = app_ask(win, "文書編集", s, NULL, (const char *const[]){"保存", "捨てる", "取消", NULL}, redraw);
    return r == 1 || (r == 0 && save(false));
}

static void open_other(void)
{
    if (!may_leave()) return;
    Field f;
    char s[sizeof path], to[sizeof path];
    snprintf(s, sizeof s, "%s", path);
    char *p = strrchr(s, '/');
    if (p) p[1] = 0;
    else absolute(s, sizeof s, "~/");
    field_set(&f, s);
    if (app_ask(win, "開く", "開くファイル", &f, (const char *const[]){"確認", "取消", NULL}, redraw) || !*f.s) return;
    const char *why = absolute(to, sizeof to, f.s) ? load(to) : "名前が長すぎる";
    if (why) app_tell(win, "文書編集", why, redraw);
}

/* ---- 検索 ---- */

static void find_next(void)
{
    if (!*looking || !len) return;
    size_t n = strlen(looking), from = sel_from() + (sel_len() ? 1 : 0);
    char *p = from < len ? memmem(buf + from, len - from, looking, n) : NULL;
    bool again = !p;
    if (!p) p = memmem(buf, len, looking, n);
    if (!p) {
        snprintf(message, sizeof message, "見つからない");
        return;
    }
    snprintf(message, sizeof message, "%s", again ? "先頭に戻った" : "");
    mark = p - buf;
    cur = mark + n;
    show_cursor();
}

static void find(void)
{
    Field f;
    field_set(&f, looking);
    f.all = *looking;
    if (app_ask(win, "検索", "探す文字列", &f, (const char *const[]){"検索", "取消", NULL}, redraw)) return;
    snprintf(looking, sizeof looking, "%s", f.s);
    find_next();
}

/* ---- 表示 ---- */

static void number(Canvas *v, int x, int w, const char *s)
{
    fill(v, x, 2, x + w - 1, 19, W);
    fill(v, x, 2, x + w - 2, 18, K);
    fill(v, x + 1, 3, x + w - 2, 18, L);
    text(v, x + w - 4 - text_width(s), 5, w, s, K);
}

static void redraw(void)
{
    Canvas v = canvas_new(cw, ch, W);
    size_t a = sel_from(), b = a + sel_len();
    for (int i = 0; i <= bar.page && bar.pos + i < nline; i++) {
        int k = bar.pos + i, y = HEAD + 4 + PITCH * i;
        size_t from = line[k], to = line_end(k);
        app_line(&v, MARGIN, y, buf + from, buf + to, K);
        size_t p = a > from ? a : from, q = b < to ? b : to;
        if (p < q) {  /* 選んだところを反転する */
            int x0 = MARGIN + width(from, p), x1 = MARGIN + width(from, q) + (buf[q - 1] == '\n' ? 6 : 0);
            for (int yy = y - 1; yy < y + PITCH - 1; yy++)
                for (int x = x0; x < x1 && x < cw - 18 && yy < ch; x++)
                    v.p[yy * v.w + x] = v.p[yy * v.w + x] == K ? W : K;
        }
        if (cur >= from && line_of(cur) == k) {
            int x = MARGIN + width(from, cur);
            fill(&v, x, y - 1, x + 1, y + 11, K);
        }
    }
    fill(&v, 0, 0, cw - 1, HEAD - 1, L);
    fill(&v, 2, 0, cw - 1, 0, D);
    fill(&v, 0, HEAD - 2, cw - 1, HEAD - 2, D);
    fill(&v, 0, HEAD - 1, cw - 1, HEAD - 1, K);
    for (int i = 0; i < NBUTTONS; i++) app_button(&v, &button[i].r, button[i].label, i == down);
    char s[64];
    size_t rows = 1, start = cur;  /* 折り返しを数えない行と桁 */
    while (start && buf[start - 1] != '\n') start--;
    for (const char *p = buf; (p = memchr(p, '\n', buf + start - p)); p++) rows++;
    snprintf(s, sizeof s, "%zu行", rows);
    number(&v, cw - 134, 66, s);
    size_t col = 1;
    for (size_t i = start; i < cur; i = forth(i)) col++;
    snprintf(s, sizeof s, "%zu桁", col);
    number(&v, cw - 66, 60, s);
    int left = button[NBUTTONS - 1].r.x + button[NBUTTONS - 1].r.w + 8;
    if (dirty) fill(&v, left, 9, left + 3, 12, K);  /* 保存していない */
    text(&v, left + 10, 5, cw - 140 - left - 10, message, K);
    fill(&v, cw - 18, HEAD, cw - 1, ch - 1, L);
    scroll_draw(&v, &bar);
    blit(&v, win, 0, 0, 0);
    canvas_free(&v);
}

/* ---- 操作 ---- */

static size_t at_point(int px, int py)
{
    int x = px / scale - MARGIN, y = py / scale - HEAD - 3;
    int i = bar.pos + (y < 0 ? -1 : y / PITCH);
    if (i < 0) return 0;
    if (i >= nline) return len;
    return at_x(i, x < 0 ? 0 : x);
}

static void act(int i)
{
    switch (i) {
    case SAVE: save(false); break;
    case SAVE_AS: save(true); break;
    case OPEN: open_other(); break;
    case UNDO: undo(false); break;
    case FIND: find(); break;
    }
}

static void move_to(size_t to, bool extend, int x)
{
    cur = to;
    if (!extend) mark = cur;
    want_x = x;
    if (now) hist[now - 1].join = false;
    show_cursor();
}

static void vertical(int by, bool extend)
{
    int i = line_of(cur), x = want_x >= 0 ? want_x : width(line[i], cur), to = i + by;
    if (to < 0) move_to(0, extend, x);
    else if (to >= nline) move_to(len, extend, x);
    else move_to(at_x(to, x), extend, x);
}

static void key(const XEvent *e)
{
    char s[4096];  /* 日本語入力の確定は長いことがある */
    KeySym k;
    int n = app_key(e, s, sizeof s, &k);
    bool shift = e->xkey.state & ShiftMask, ctrl = e->xkey.state & ControlMask;
    KeySym plain = XLookupKeysym((XKeyEvent *)&e->xkey, 0);
    Time t = e->xkey.time;
    int i = line_of(cur);
    if (n || k == NoSymbol || !IsModifierKey(k)) *message = 0;
    if (ctrl) switch (plain) {
    case XK_s: save(shift); return;
    case XK_o: open_other(); return;
    case XK_f: find(); return;
    case XK_g: find_next(); return;
    case XK_z: undo(shift); return;
    case XK_y: undo(true); return;
    case XK_a: mark = 0; cur = len; return;
    case XK_c: copy(t); return;
    case XK_x: copy(t); if (sel_len()) type("", 0); return;
    case XK_v: paste(t); return;
    case XK_Home: move_to(0, shift, -1); return;
    case XK_End: move_to(len, shift, -1); return;
    }
    switch (k) {
    case XK_Left: case XK_KP_Left: move_to(sel_len() && !shift ? sel_from() : back(cur), shift, -1); return;
    case XK_Right: case XK_KP_Right: move_to(sel_len() && !shift ? sel_from() + sel_len() : forth(cur), shift, -1); return;
    case XK_Up: case XK_KP_Up: vertical(-1, shift); return;
    case XK_Down: case XK_KP_Down: vertical(1, shift); return;
    case XK_Page_Up: case XK_KP_Page_Up: vertical(-bar.page, shift); return;
    case XK_Page_Down: case XK_KP_Page_Down: vertical(bar.page, shift); return;
    case XK_Home: case XK_KP_Home: move_to(line[i], shift, -1); return;
    case XK_End: case XK_KP_End: move_to(at_x(i, 1 << 20), shift, -1); return;
    case XK_F3: find_next(); return;
    case XK_BackSpace:
        if (sel_len()) type("", 0);
        else change(back(cur), cur - back(cur), "", 0);
        return;
    case XK_Delete: case XK_KP_Delete:
        if (sel_len()) type("", 0);
        else change(cur, forth(cur) - cur, "", 0);
        return;
    case XK_Return: case XK_KP_Enter: type("\n", 1); return;
    case XK_Tab: type("\t", 1); return;
    }
    if (!ctrl && !(e->xkey.state & Mod1Mask) && n > 0 && (unsigned char)*s >= 0x20 && *s != 0x7f) type(s, n);
}

int edit_main(const char *name)
{
    char first[sizeof path] = "";
    if (!(buf = calloc(1, cap = 64))) return 1;
    win = app_window("edit", "文書編集", cw, ch, APP_NORMAL);
    app_resizable(win, 380, 100);
    layout();
    set_title();
    const char *why = NULL;
    XMapWindow(dpy, win);
    app_input(win);
    if (name) why = absolute(first, sizeof first, name) ? load(first) : "名前が長すぎる";
    if (why) app_tell(win, "文書編集", why, redraw);
    bool dragging = false;
    Time pressed = 0;
    for (;;) {
        XEvent e;
        bool got = app_event(&e, scroll_wait(&bar));
        if (scroll_repeat(&bar)) redraw();
        if (!got || app_clipboard(&e)) continue;
        if (app_closed(&e) && may_leave()) break;
        if (scroll_event(&bar, &e)) {
            if (!XPending(dpy)) redraw();
            continue;
        }
        if (e.type == Expose && !e.xexpose.count) redraw();
        if (e.type == ConfigureNotify || e.type == ClientMessage) {
            XWindowAttributes a;
            XGetWindowAttributes(dpy, win, &a);
            if (a.width / scale != cw || a.height / scale != ch) {
                size_t top = line[bar.pos];
                cw = a.width / scale;
                ch = a.height / scale;
                layout();
                scroll_to(&bar, line_of(top));
                redraw();
            }
        }
        if (e.type == KeyPress) {
            key(&e);
            if (!XPending(dpy)) redraw();
        }
        if (e.type == ButtonPress && e.xbutton.button == Button1) {
            *message = 0;
            for (int i = 0; i < NBUTTONS; i++)
                if (app_in(&button[i].r, e.xbutton.x, e.xbutton.y)) held = down = i;
            if (held < 0 && e.xbutton.y / scale >= HEAD) {
                size_t to = at_point(e.xbutton.x, e.xbutton.y);
                bool twice = to == cur && !sel_len() && (uint32_t)(e.xbutton.time - pressed) < 400;
                move_to(to, e.xbutton.state & ShiftMask, -1);
                if (twice) {  /* 続けて 2 回押すと、その行を選ぶ */
                    mark = cur;
                    while (mark && buf[mark - 1] != '\n') mark--;
                    while (cur < len && buf[cur] != '\n') cur++;
                } else dragging = true;
                pressed = e.xbutton.time;
            }
            redraw();
        }
        if (e.type == MotionNotify) {
            if (held >= 0) {
                int i = app_in(&button[held].r, e.xmotion.x, e.xmotion.y) ? held : -1;
                if (i != down) down = i, redraw();
            } else if (dragging) {
                size_t to = at_point(e.xmotion.x, e.xmotion.y);
                if (to != cur) move_to(to, true, -1);
                if (!XPending(dpy)) redraw();
            }
        }
        if (e.type == ButtonRelease && e.xbutton.button == Button1) {
            int i = held >= 0 && app_in(&button[held].r, e.xbutton.x, e.xbutton.y) ? held : -1;
            dragging = false;
            held = down = -1;
            redraw();
            if (i >= 0) {
                act(i);
                redraw();
            }
        }
    }
    XCloseDisplay(dpy);
    return 0;
}
