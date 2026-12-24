/* 拡大の倍率をアプリに知らせる。GTK と Firefox は XSETTINGS、Qt と端末は Xft.dpi を見る。
   デスクトップ環境が XSETTINGS を提供しているときは、そちらに任せて何もしない */
#include "sxw.h"
#include <X11/Xatom.h>
#include <X11/Xresource.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* RESOURCE_MANAGER に書き足す行の目印。異常終了で残っていても、次に起動したときに見つけて取り除く。利用者が自分で書いた
   コメントと同じにならないようにする */
#define MARK "! The next line was added by s-x-window and will be removed when it exits\n"
#define MARK_NL "! The next line was added by s-x-window, after a newline, and will be removed when it exits\n"  /* 元の内容が改行で終わっていなかったので、補った */

static Window owner;

/* 全体を読めたか、もともとないときに真を返す。途中までしか読めなかったものを書き戻すと、残りが失われる */
static bool read_resources(char **s)
{
    Atom type = None;
    int format = 0;
    unsigned long n = 0, after = 0;
    unsigned char *p = NULL;
    *s = NULL;
    if (XGetWindowProperty(dpy, RootWindow(dpy, 0), XA_RESOURCE_MANAGER, 0, 1 << 20, False, XA_STRING, &type, &format,
                           &n, &after, &p) != Success)
        return false;
    if (type == XA_STRING && format == 8 && p) *s = strndup((char *)p, n);
    if (p) XFree(p);
    return type == None || (*s && !after);
}

static void write_resources(const char *s)
{
    if (*s) XChangeProperty(dpy, RootWindow(dpy, 0), XA_RESOURCE_MANAGER, XA_STRING, 8, PropModeReplace,
                            (const unsigned char *)s, (int)strlen(s));
    else XDeleteProperty(dpy, RootWindow(dpy, 0), XA_RESOURCE_MANAGER);
}

/* ~/.Xdefaults の中身。なければ NULL */
static char *read_xdefaults(void)
{
    const char *home = getenv("HOME");
    char path[4096];
    if (!home || snprintf(path, sizeof path, "%s/.Xdefaults", home) >= (int)sizeof path) return NULL;
    struct stat st;
    if (stat(path, &st) || !S_ISREG(st.st_mode)) return NULL;
    FILE *f = fopen(path, "re");
    if (!f) return NULL;
    char *s = malloc(1 << 20);
    size_t n = s ? fread(s, 1, (1 << 20) - 1, f) : 0;
    fclose(f);
    if (s) s[n] = 0;
    return s;
}

/* 書き足した Xft.dpi の値。xrdb -merge で目印の行が消えても見分けられるように、別のプロパティにも書いておく */
static Atom wrote_atom(void) { return XInternAtom(dpy, "_SXW_XFT_DPI", False); }

static long wrote(void)
{
    unsigned long n;
    long *p = get_prop(RootWindow(dpy, 0), wrote_atom(), XA_CARDINAL, &n), v = p ? *p : 0;
    if (p) XFree(p);
    return v;
}

static void set_wrote(long dpi)
{
    if (dpi) XChangeProperty(dpy, RootWindow(dpy, 0), wrote_atom(), XA_CARDINAL, 32, PropModeReplace, (unsigned char *)&dpi, 1);
    else XDeleteProperty(dpy, RootWindow(dpy, 0), wrote_atom());
}

/* 1 行まるごとの mark。ほかの行の途中にある同じ文字列とは区別する */
static char *line_at(char *s, const char *mark)
{
    char *p = strstr(s, mark);
    while (p && p > s && p[-1] != '\n') p = strstr(p + 1, mark);
    return p;
}

/* 自分で書き足したものを取り除く。中身を変えたら true。ほかのプログラムが後から書き足したものは残す */
static bool strip(char *s)
{
    const char key[] = "Xft.dpi:\t";
    char *nl = line_at(s, MARK_NL), *p = nl ? nl : line_at(s, MARK), *end = NULL;
    const bool marked = p;
    const long mine = wrote();
    if (p) {
        char *v = p + strlen(nl ? MARK_NL : MARK);
        long dpi = strncmp(v, key, sizeof key - 1) ? 0 : strtol(v + sizeof key - 1, &end, 10);
        if (dpi > 0 && dpi % 96 == 0 && (mine <= 0 || dpi == mine) && *end == '\n') {
            memmove(p, end + 1, strlen(end));
            if (nl && !*p && p > s) p[-1] = 0;  /* 補った改行も取り除く */
            return true;
        }
        /* 書き換えられていれば、利用者の指定とみなす。次に起動したときに間違えないよう、目印だけを取り除く */
        memmove(p, v, strlen(v) + 1);
    }
    char line[64];
    snprintf(line, sizeof line, "%s%ld\n", key, mine);
    if (mine <= 0) return marked;
    p = line_at(s, line);
    if (!p) return marked;
    memmove(p, p + strlen(line), strlen(p + strlen(line)) + 1);
    return true;
}

static double dpi_in(const char *s)
{
    XrmInitialize();
    XrmDatabase db = XrmGetStringDatabase(s);
    char *type;
    XrmValue v;
    double dpi = 0;
    if (db && XrmGetResource(db, "Xft.dpi", "Xft.Dpi", &type, &v) && v.addr) dpi = atof(v.addr);
    if (db) XrmDestroyDatabase(db);
    return dpi;
}

/* デスクトップ環境や利用者が指定した Xft.dpi。なければ 0 */
double xft_dpi(void)
{
    char *s;
    read_resources(&s);
    if (s) strip(s);
    if (!s || !*s) {
        free(s);
        s = read_xdefaults();
    }
    double dpi = s ? dpi_in(s) : 0;
    free(s);
    return dpi;
}

static int put(unsigned char *b, int n, const char *name, int32_t value)
{
    uint16_t len = strlen(name);
    uint32_t serial = 0;
    b[n] = b[n + 1] = 0;  /* 整数 */
    memcpy(b + n + 2, &len, 2);
    memset(b + n + 4, 0, (len + 3) & ~3);
    memcpy(b + n + 4, name, len);
    n += 4 + ((len + 3) & ~3);
    memcpy(b + n, &serial, 4);
    memcpy(b + n + 4, &value, 4);
    return n + 8;
}

/* file は ~/.Xdefaults があるかどうか */
static void offer(bool file)
{
    char *s;
    bool whole = read_resources(&s), stale = whole && s && strip(s);
    char name[32];
    snprintf(name, sizeof name, "_XSETTINGS_S%d", screen);
    Atom sel = XInternAtom(dpy, name, False), prop = XInternAtom(dpy, "_XSETTINGS_SETTINGS", False);
    /* 再起動の前に倍率を知らせてあれば、1 倍でも知らせ直す。GTK は、知らせがなくなっても前の倍率のままにする */
    const int tell = conf.announce ? scale : 1;
    const bool again = getenv("SXW_RESTARTED") && getenv("SXW_ANNOUNCED");
    if ((tell == 1 && !again) || XGetSelectionOwner(dpy, sel) != None) {
        unsetenv("SXW_ANNOUNCED");
        if (stale) write_resources(s);
        set_wrote(0);
        free(s);
        return;
    }
    /* RESOURCE_MANAGER を新しく作ると、アプリが ~/.Xdefaults を読まなくなるので、あれば何も書かない */
    set_wrote(0);
    if (tell > 1 && whole && (s && *s ? dpi_in(s) <= 0 : !file)) {
        size_t l = (s ? strlen(s) : 0) + sizeof MARK_NL + 32;
        char *t = malloc(l);
        if (t) {
            const char *nl = s && *s && s[strlen(s) - 1] != '\n' ? "\n" : "";
            snprintf(t, l, "%s%s%sXft.dpi:\t%d\n", s ? s : "", nl, *nl ? MARK_NL : MARK, 96 * tell);
            write_resources(t);
            set_wrote(96 * tell);
            free(t);
        }
    } else if (stale) {
        write_resources(s);
    }
    free(s);

    unsigned char b[256] = {0};
    const uint16_t probe = 1;
    const uint32_t count = 3;
    b[0] = *(const unsigned char *)&probe ? LSBFirst : MSBFirst;
    memcpy(b + 8, &count, 4);
    int n = 12;
    n = put(b, n, "Gdk/UnscaledDPI", 96 * 1024);
    n = put(b, n, "Gdk/WindowScalingFactor", tell);
    n = put(b, n, "Xft/DPI", 96 * 1024 * tell);
    Time now = server_time();
    owner = XCreateWindow(dpy, root, -10, -10, 1, 1, 0, 0, InputOnly, CopyFromParent, CWOverrideRedirect,
                          &(XSetWindowAttributes){.override_redirect = True});
    XLowerWindow(dpy, owner);
    XChangeProperty(dpy, owner, prop, prop, 8, PropModeReplace, b, n);
    XSetSelectionOwner(dpy, sel, owner, now);
    if (XGetSelectionOwner(dpy, sel) != owner) {
        XDestroyWindow(dpy, owner);
        owner = None;
        return;
    }
    XEvent ev = {.xclient = {.type = ClientMessage, .window = root, .format = 32}};
    ev.xclient.message_type = XInternAtom(dpy, "MANAGER", False);
    ev.xclient.data.l[0] = now;
    ev.xclient.data.l[1] = sel;
    ev.xclient.data.l[2] = owner;
    XSendEvent(dpy, root, False, StructureNotifyMask, &ev);
    if (tell > 1) setenv("SXW_ANNOUNCED", "1", 1);
    else unsetenv("SXW_ANNOUNCED");  /* 1 倍だと一度知らせれば、次の再起動からは要らない */
}

void xsettings_init(void)
{
    char *file = read_xdefaults();  /* サーバーを止めている間にファイルを読まない */
    XGrabServer(dpy);  /* 持ち主を確かめてから自分がなるまでの間に、ほかのプログラムがなることがある */
    offer(file != NULL);
    XUngrabServer(dpy);
    free(file);
}

/* 書き足した Xft.dpi を取り除く。読んでから書くまでの間にほかのプログラムが書き換えないよう、サーバーをグラブして呼ぶ */
static void restore_resources(void)
{
    char *s;
    if (read_resources(&s) && s && strip(s)) write_resources(s);
    set_wrote(0);
    free(s);
}

/* ほかのプログラムが XSETTINGS を提供し始めたら譲る */
bool xsettings_lost(Window w)
{
    if (!owner || w != owner) return false;
    XDestroyWindow(dpy, owner);
    owner = None;
    XGrabServer(dpy);
    restore_resources();  /* GTK と Qt で倍率が食い違わないようにする */
    XUngrabServer(dpy);
    return true;
}

void xsettings_tini(void)
{
    restore_resources();
    if (owner) XDestroyWindow(dpy, owner);
    owner = None;
}
