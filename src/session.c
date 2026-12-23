/* 画面の登録。開いているウィンドウの位置と、開いたコマンドをファイルに書き、次に始めたときに開き直す */
#define _GNU_SOURCE  /* strsep */
#include "sxw.h"
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define SAVE_AFTER 2000    /* 最後に変わってから書くまでのミリ秒 */
#define WAIT_FOR 60000     /* 開き直したウィンドウを待つミリ秒 */
#define ENDING_FOR 60000

typedef struct {
    Place place;
    char *name, *class;    /* WM_CLASS */
} Saved;

static Saved *waiting;     /* 開くのを待っているウィンドウ */
static int nwaiting;
static long long give_up, save_at, ending_until;

static void forget(int i)
{
    free(waiting[i].name);
    free(waiting[i].class);
    memmove(waiting + i, waiting + i + 1, (--nwaiting - i) * sizeof *waiting);
}

/* 開き直している途中で登録すると、まだ開いていないものが抜けてしまう。開かないままのものは、あきらめる */
static bool still_opening(void)
{
    if (now_ms() >= give_up)
        while (nwaiting) forget(nwaiting - 1);
    return nwaiting;
}

/* ~/.local/state/s-x-window/file。作れなければ false */
static bool path(char *s, size_t n, const char *file, bool make)
{
    const char *state = getenv("XDG_STATE_HOME"), *home = getenv("HOME");
    int len = state && *state == '/' ? snprintf(s, n, "%s/s-x-window/%s", state, file)
              : home ? snprintf(s, n, "%s/.local/state/s-x-window/%s", home, file) : -1;
    if (len < 0 || (size_t)len + 8 > n) return false;
    if (!make) return true;
    for (char *p = strchr(s + 1, '/'); p; p = strchr(p + 1, '/')) {
        *p = 0;
        if (mkdir(s, 0700) && errno != EEXIST) return false;
        *p = '/';
    }
    return true;
}

/* 書き終えてから名前を替えるので、途中で止まっても前の内容が残る */
static bool write_file(const char *file, const char *data, size_t n)
{
    char to[4096], tmp[4104];
    if (!path(to, sizeof to, file, true)) return false;
    snprintf(tmp, sizeof tmp, "%s.tmp", to);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    bool ok = true;
    for (size_t at = 0; ok && at < n;) {
        ssize_t w = write(fd, data + at, n - at);
        if (w > 0) at += w;
        else ok = w < 0 && errno == EINTR;
    }
    if (ok && fsync(fd)) ok = false;
    if (close(fd)) ok = false;
    if (ok && !rename(tmp, to)) return true;
    unlink(tmp);
    return false;
}

void session_settings(bool *always, bool *at_exit)
{
    *always = *at_exit = false;
    char p[4096], line[64];
    FILE *f = path(p, sizeof p, "settings", false) ? fopen(p, "re") : NULL;
    while (f && fgets(line, sizeof line, f)) {
        if (!strcmp(line, "always 1\n")) *always = true;
        if (!strcmp(line, "at-exit 1\n")) *at_exit = true;
    }
    if (f) fclose(f);
}

bool session_set(bool always, bool at_exit)
{
    char s[64];
    int n = snprintf(s, sizeof s, "always %d\nat-exit %d\n", always, at_exit);
    return write_file("settings", s, n);
}

/* ---- 登録 ---- */

static void quote(FILE *f, const char *s)
{
    fputc('\'', f);
    for (; *s; s++) {
        if (*s == '\'') fputs("'\\''", f);
        else fputc(*s, f);
    }
    fputc('\'', f);
}

/* pid のプロセスの引数を arg に読む。大きさを返す。読めないか、改行が入っていれば 0 */
static size_t arguments(long pid, char *arg, size_t size)
{
    char p[64];
    snprintf(p, sizeof p, "/proc/%ld/cmdline", pid);
    FILE *f = fopen(p, "re");
    size_t n = f ? fread(arg, 1, size - 1, f) : 0;
    if (f) fclose(f);
    arg[n] = 0;
    return n < size - 1 && !memchr(arg, '\n', n) ? n : 0;
}

/* pid のプロセスのコマンドを書く */
static bool command_of(FILE *out, long pid)
{
    char arg[65536];
    size_t n = arguments(pid, arg, sizeof arg);
    if (!n) return false;
    /* gnome-terminal のウィンドウは、D-Bus から起動されるサーバーが開いている */
    const char *base = strrchr(arg, '/');
    if (!strcmp(base ? base + 1 : arg, "gnome-terminal-server")) {
        fputs("exec gnome-terminal", out);
        return true;
    }
    fputs("exec", out);
    for (char *a = arg; a < arg + n; a += strlen(a) + 1) {
        fputc(' ', out);
        quote(out, a);
    }
    return true;
}

/* 付属アプリのコマンド。-app から後ろだけを使う */
static bool own_command(FILE *out, long pid)
{
    char arg[65536];
    size_t n = arguments(pid, arg, sizeof arg);
    char *a = arg;
    while (a < arg + n && strcmp(a, "-app") && strcmp(a, "--app")) a += strlen(a) + 1;
    if (a >= arg + n) return false;
    fputs("exec \"$SXW_SELF\"", out);
    for (; a < arg + n; a += strlen(a) + 1) {
        fputc(' ', out);
        quote(out, a);
    }
    return true;
}

/* このマシンで動いているアプリか。確かめられなければ false (よそのコマンドを、ここで実行しないように) */
static bool local(Window w)
{
    char here[256] = "";
    XTextProperty t;
    if (gethostname(here, sizeof here - 1) || !*here || !XGetWMClientMachine(dpy, w, &t)) return false;
    const char *name = t.value ? (const char *)t.value : "";
    bool same = !strcasecmp(name, here);
    if (!same && !strchr(name, '.') != !strchr(here, '.')) {  /* 片方だけがドメインまで書いてある */
        size_t n = strcspn(name, "."), m = strcspn(here, ".");
        same = n == m && !strncasecmp(name, here, n);
    }
    if (t.value) XFree(t.value);
    return same;
}

/* ウィンドウを開いたコマンド。同じプロセスの 2 つ目からのウィンドウには書かない。分からなければ false */
static bool write_command(FILE *f, Window w, const XClassHint *ch, long *pids, int *npids)
{
    unsigned long n = 0;
    long *p = get_prop(w, XInternAtom(dpy, "_NET_WM_PID", False), XA_CARDINAL, &n);
    long pid = p && n ? *p : 0;
    if (p) XFree(p);
    if (!local(w)) return false;
    for (int i = 0; pid && i < *npids; i++)
        if (pids[i] == pid) return true;
    if (!strcmp(ch->res_class, "S-x-window")) {  /* 付属アプリ。倍率や置き場所が変わっていてもよいように書く */
        if (pid <= 0 || !own_command(f, pid)) return false;
    } else {
        char **argv = NULL;
        int argc = 0;
        bool ok = false;
        if (XGetCommand(dpy, w, &argv, &argc) && argc > 0) {
            ok = true;
            for (int i = 0; i < argc; i++) ok = ok && !strchr(argv[i], '\n');
            if (ok) fputs("exec", f);
            for (int i = 0; ok && i < argc; i++) {
                fputc(' ', f);
                quote(f, argv[i]);
            }
        }
        if (argv) XFreeStringList(argv);
        if (!ok && (pid <= 0 || !command_of(f, pid))) return false;
    }
    if (pid) pids[(*npids)++] = pid;
    return true;
}

/* 1 つのウィンドウを 1 行で書く。x y 幅 高さ 最大化、名前、クラス、コマンド */
static void write_client(FILE *out, const Client *c, long *pids, int *npids)
{
    if (c->unmanaged_type || c->dialog || c->transient_for) return;
    XClassHint ch = {0};
    char *cmd = NULL;
    size_t n = 0;
    FILE *f = open_memstream(&cmd, &n);
    if (!f) return;
    trap_errors();
    bool ok = XGetClassHint(dpy, c->win, &ch) && ch.res_name && ch.res_class &&
              !strpbrk(ch.res_name, "\t\n") && !strpbrk(ch.res_class, "\t\n") && write_command(f, c->win, &ch, pids, npids);
    if (untrap_errors()) ok = false;  /* 調べている間に閉じた */
    fclose(f);
    Rect r = c->maximized ? c->saved : c->fullscreen ? c->normal : (Rect){c->x, c->y, c->w, c->h};
    if (ok) fprintf(out, "%d %d %d %d %d\t%s\t%s\t%s\n", r.x, r.y, r.w, r.h, c->maximized, ch.res_name, ch.res_class, cmd);
    if (ch.res_name) XFree(ch.res_name);
    if (ch.res_class) XFree(ch.res_class);
    free(cmd);
}

void session_save(void)
{
    int n = 0, npids = 0;
    for (Client *c = clients; c; c = c->next) n++;
    const Client **list = malloc((n + 1) * sizeof *list);
    long *pids = malloc((n + 1) * sizeof *pids);
    char *data = NULL;
    size_t len = 0;
    FILE *f = open_memstream(&data, &len);
    if (list && pids && f) {
        int i = 0;
        for (Client *c = clients; c; c = c->next) list[i++] = c;
        while (i-- > 0) write_client(f, list[i], pids, &npids);  /* 後ろのものから開き直す */
    }
    if (f && !fclose(f) && list && pids && !write_file("screen", data, len)) perror("s-x-window: 画面を登録できない");
    free(data);
    free(list);
    free(pids);
}

void session_changed(void) { save_at = now_ms() + SAVE_AFTER; }

int session_timeout(void)
{
    if (!save_at) return -1;
    long long t = save_at - now_ms();
    return t > 0 ? (int)t : 0;
}

void session_tick(void)
{
    if (!save_at || now_ms() < save_at) return;
    save_at = 0;
    bool always, at_exit;
    session_settings(&always, &at_exit);
    if (!always || now_ms() < ending_until) return;
    if (still_opening()) save_at = give_up;
    else session_save();
}

/* 電源を切るときなどは、アプリが先に終わっていくので、いま登録しておく */
void session_ending(void)
{
    session_exit();
    ending_until = now_ms() + ENDING_FOR;
}

void session_exit(void)
{
    bool always, at_exit;
    session_settings(&always, &at_exit);
    if ((always || at_exit) && now_ms() >= ending_until && !still_opening()) session_save();
}

/* ---- 開き直す ---- */

void session_restore(void)
{
    char p[4096], *line = NULL;
    size_t cap = 0;
    ssize_t n;
    FILE *f = path(p, sizeof p, "screen", false) ? fopen(p, "re") : NULL;
    if (!f) return;
    while ((n = getline(&line, &cap, f)) > 0) {
        Saved s = {0};
        int max = 0, at = 0;
        if (line[n - 1] == '\n') line[n - 1] = 0;
        if (sscanf(line, "%d %d %d %d %d%n", &s.place.r.x, &s.place.r.y, &s.place.r.w, &s.place.r.h, &max, &at) != 5 ||
            line[at] != '\t')
            continue;
        s.place.maximized = max;
        char *rest = line + at + 1, *name = strsep(&rest, "\t"), *class = strsep(&rest, "\t");
        if (!name || !class || !rest) continue;
        if (s.place.r.x < -32767 || s.place.r.x > 32767 || s.place.r.y < -32767 || s.place.r.y > 32767 || s.place.r.w < 1 || s.place.r.w > 32767 ||
            s.place.r.h < 1 || s.place.r.h > 32767)
            continue;
        Saved *q = realloc(waiting, (nwaiting + 1) * sizeof *q);
        if (!q) break;
        waiting = q;
        s.name = strdup(name);
        s.class = strdup(class);
        waiting[nwaiting++] = s;
        if (*rest) spawn(rest);
    }
    free(line);
    fclose(f);
    give_up = now_ms() + WAIT_FOR;
}

bool session_claim(Window w, Place *p)
{
    if (!still_opening()) return false;  /* 後から自分で開いたものまで動かさない */
    XClassHint ch = {0};
    bool found = false;
    if (!XGetClassHint(dpy, w, &ch)) return false;
    for (int i = 0; ch.res_name && ch.res_class && i < nwaiting && !found; i++)
        if (!strcmp(waiting[i].name, ch.res_name) && !strcmp(waiting[i].class, ch.res_class)) {
            *p = waiting[i].place;
            forget(i);
            found = true;
        }
    if (ch.res_name) XFree(ch.res_name);
    if (ch.res_class) XFree(ch.res_class);
    return found;
}
