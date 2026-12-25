/* 画面の登録。開いているウィンドウの位置と、開いたコマンドをファイルに書き、次に始めたときに開き直す */
#define _GNU_SOURCE  /* strsep */
#include "sxw.h"
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <X11/extensions/XRes.h>
#include <dirent.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <limits.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>

#define SAVE_AFTER 2000    /* 最後に変わってから書くまでのミリ秒 */
#define WAIT_FOR 60000     /* 開き直したウィンドウを待つミリ秒 */

typedef struct {
    Place place;
    char *name, *class;    /* WM_CLASS */
    char *cmd;             /* 同じプロセスの 2 つ目からは空 */
    char *opener;          /* このウィンドウを開くコマンド。2 つ目からも、1 つ目の cmd と同じ */
    pid_t pid;             /* opener を実行したプロセス */
    int group;             /* 同じプロセスが開いていたウィンドウに共通の番号。なければ 0。読んだときに負の番号を振る */
    int written;           /* ファイルに書いてあった番号 */
    pid_t server;          /* group がなく、同じコマンドのほかのウィンドウをもう開いたプロセス */
    pid_t owner;           /* 同じ group のどれかをもう開いたプロセス */
} Saved;

static Saved *waiting;     /* 開くのを待っているウィンドウ */
static int nwaiting;
static long long give_up, save_at;
static bool ending;  /* 電源を切るなどの途中。アプリが先に終わっていくので、登録しない */

/* 登録した位置に戻したウィンドウ */
static Window *placed;
static int nplaced;

/* 登録と合いそうだが、実行したコマンドがまだ残っているので、どれが開いたのか決められないウィンドウ。コマンドが終わったら
   照らし合わせ直す。それまでに動かされていれば、登録と合ったことにするだけで、位置は変えない */
typedef struct { Window win; int group; bool seen; Rect at; } Held;  /* group は、合いそうな登録のもの */
static Held held[16];
static int nheld;
static long long next_try;

static void note_placed(Window w)
{
    Window *more = realloc(placed, (nplaced + 1) * sizeof *more);
    if (more) placed = more, placed[nplaced++] = w;
}

static bool was_placed(Window w)
{
    for (int i = 0; i < nplaced; i++)
        if (placed[i] == w) return true;
    return false;
}

static void forget(int i)
{
    free(waiting[i].name);
    free(waiting[i].class);
    free(waiting[i].cmd);
    free(waiting[i].opener);
    memmove(waiting + i, waiting + i + 1, (--nwaiting - i) * sizeof *waiting);
}

/* 開かないままのものは、あきらめる */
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
    snprintf(tmp, sizeof tmp, "%s.XXXXXX", to);  /* 同じ利用者のほかの s-x-window が、同時に書くことがある */
    int fd = mkostemp(tmp, O_CLOEXEC);  /* 本人だけが読める */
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

/* /proc/PID/file のリンク先。読めなければ空で、false を返す */
static bool link_of(long pid, const char *file, char *s, size_t size)
{
    char p[64];
    snprintf(p, sizeof p, "/proc/%ld/%s", pid, file);
    ssize_t n = readlink(p, s, size - 1);
    s[n > 0 ? n : 0] = 0;
    return n > 0 && n < (ssize_t)size - 1;
}

/* ふつうのファイルだけを、待たされずに開く */
static FILE *open_file(const char *p)
{
    struct stat st;
    const int fd = open(p, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    FILE *f = fd >= 0 && !fstat(fd, &st) && S_ISREG(st.st_mode) ? fdopen(fd, "r") : NULL;
    if (fd >= 0 && !f) close(fd);
    return f;
}

/* /proc/PID/file の中身。大きさを返す。読めないか、入りきらなければ 0 */
static size_t contents(long pid, const char *file, char *s, size_t size)
{
    char p[64];
    snprintf(p, sizeof p, "/proc/%ld/%s", pid, file);
    FILE *f = open_file(p);  /* コンテナの中のファイルは、名前つきパイプかもしれない */
    size_t n = f ? fread(s, 1, size - 1, f) : 0;
    if (f) fclose(f);
    if (n == size - 1) n = 0;
    s[n] = 0;
    return n;
}

/* s の sep で区切った行のうち、key で始まるものの残りを name に入れる。コマンドに書けない名前なら false */
static bool package(const char *s, size_t n, char sep, const char *key, char *name, size_t size)
{
    const char *end = s + n;
    for (const char *p = s, *q; p < end; p = q + 1) {
        q = memchr(p, sep, end - p);
        if (!q) q = end;
        size_t k = strlen(key), l = q - p;
        if (l <= k || strncmp(p, key, k)) continue;
        if (l - k >= size) return false;
        memcpy(name, p + k, l - k);
        name[l - k] = 0;
        return *name != '-' && strspn(name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") == l - k;
    }
    return false;
}

/* snap と flatpak のアプリは、cmdline のとおりに実行すると、隔離されずに動くか、見つからない。それぞれの
   コマンドで開く。どちらかなら true。書けなければ、何も書かない */
static bool packaged(FILE *out, long pid)
{
    static char s[1 << 18];
    char own[128], other[128], exe[4096], name[256];
    link_of(pid, "exe", exe, sizeof exe);
    bool apart = !link_of(getpid(), "ns/mnt", own, sizeof own) || !link_of(pid, "ns/mnt", other, sizeof other) ||
                 strcmp(own, other);
    if (!apart && strncmp(exe, "/snap/", 6)) return false;
    /* AppArmor のラベルは「snap.名前.アプリ (enforce)」。1 つの snap に、アプリがいくつもあることがある */
    size_t n = contents(pid, "attr/current", s, sizeof s);
    char *mode = memchr(s, ' ', n);
    if (package(s, mode ? (size_t)(mode - s) : n, '\n', "snap.", name, sizeof name) && strchr(name, '.')) {
        char *dot = strchr(name, '.');  /* 「snap.firefox.firefox」は、「firefox」で起動する */
        if ((size_t)(dot - name) == strlen(dot + 1) && !strncmp(name, dot + 1, dot - name)) *dot = 0;
        fprintf(out, "exec snap run %s", name);
        return true;
    }
    n = contents(pid, "environ", s, sizeof s);
    if (package(s, n, 0, "SNAP_INSTANCE_NAME=", name, sizeof name)) {
        fprintf(out, "exec snap run %s", name);
        return true;
    }
    n = contents(pid, "root/.flatpak-info", s, sizeof s);
    if (package(s, n, '\n', "name=", name, sizeof name)) fprintf(out, "exec flatpak run %s", name);
    return true;
}

/* 実行するファイルを path に入れる。name は 1 つ目の引数で、アプリの作業ディレクトリや PATH がこちらと違うと、
   同じ名前の別のファイルになる。/proc/PID/exe と同じファイルかを確かめる */
static bool program(long pid, const char *name, const char *cwd, char *path, size_t size)
{
    char exe[64];
    struct stat own, st;
    snprintf(exe, sizeof exe, "/proc/%ld/exe", pid);
    const size_t len = strlen(name) + 1;
    if (stat(exe, &own) || len > size) return false;
#define SAME(p) (!stat(p, &st) && st.st_dev == own.st_dev && st.st_ino == own.st_ino)
    if (*name == '/') {
        memcpy(path, name, len);
        if (SAME(path)) return true;
    } else if (strchr(name, '/')) {
        return snprintf(path, size, "%s/%s", cwd, name) < (int)size && SAME(path);
    } else if (*name) {
        /* アプリの PATH で探す。Python の仮想環境のように、同じファイルへのリンクでも、場所によって動きが変わるものがある */
        static char env[131072];
        const char *dirs = getenv("PATH");
        const size_t n = contents(pid, "environ", env, sizeof env);
        for (const char *e = env; e < env + n; e += strlen(e) + 1)
            if (!strncmp(e, "PATH=", 5)) {
                dirs = e + 5;
                break;
            }
        for (const char *p = dirs ? dirs : ""; *p; p += *p == ':') {
            const size_t l = strcspn(p, ":");
            struct stat first;
            const bool fits = snprintf(path, size, "%.*s/%s", (int)l, p, name) < (int)size;
            p += l;
            if (!l || !fits || *path != '/' || access(path, X_OK) || stat(path, &first) || !S_ISREG(first.st_mode)) continue;
            if (SAME(path)) return true;  /* 見つけた場所で書く。次に始めるときの PATH やフォルダでは、違うものになりうる */
            break;
        }
    }
    return link_of(pid, "exe", path, size) && !strchr(path, '\n') && SAME(path);
#undef SAME
}

/* スクリプトを実行するプログラムか。name は、パスか名前 */
static bool interpreter(const char *name)
{
    static const char *const list[] = {"python", "perl", "ruby", "node", "gjs", "lua", "wish", "tclsh", "bash", "dash", "sh"};
    const char *base = strrchr(name, '/');
    base = base ? base + 1 : name;
    for (size_t i = 0; i < sizeof list / sizeof *list; i++) {
        const size_t l = strlen(list[i]);
        if (!strncmp(base, list[i], l) && !base[l + strspn(base + l, "0123456789.")]) return true;
    }
    return false;
}

/* D-Bus から起動されるアプリを開き直すと、--gapplication-service のない、ふつうのプロセスになる。次に登録するときにも
   ウィンドウごとのコマンドが要ると分かるように、環境変数にプロセスの番号を入れておく。番号が違えば、そのアプリが
   実行したほかのアプリが、引き継いだだけ */
#define EACH "SXW_EACH"
#define OPENED "SXW_OPENED"  /* 登録した画面のために実行したプロセスの番号 */
static bool has_env(long pid, const char *want)
{
    char env[131072];
    const size_t n = contents(pid, "environ", env, sizeof env);
    for (const char *e = env; e < env + n; e += strlen(e) + 1)
        if (!strcmp(e, want)) return true;
    return false;
}

static bool opened_each(long pid)
{
    char want[64];
    snprintf(want, sizeof want, EACH "=%ld", pid);
    return has_env(pid, want);
}

/* 作業ディレクトリが own なら、起動したときから変えていないと確かめる。シェルは、環境変数 PWD に入れて起動する */
static bool never_moved(long pid, const struct stat *own)
{
    char env[131072];
    struct stat st;
    const size_t n = contents(pid, "environ", env, sizeof env);
    for (const char *e = env; e < env + n; e += strlen(e) + 1)
        if (!strncmp(e, "PWD=/", 5)) return !stat(e + 4, &st) && st.st_dev == own->st_dev && st.st_ino == own->st_ino;
    return false;
}

static bool found_at(const char *cwd, const char *path)
{
    char at[8192];
    if (*path == '/') return !access(path, F_OK);
    return snprintf(at, sizeof at, "%s/%s", cwd, path) < (int)sizeof at && !access(at, F_OK);
}

/* python3 などの引数 (arg から end まで) のうち、実行しているスクリプト。-c の後のプログラムの文と、-m の後のモジュールの
   名前も含む。引数がなければ arg、スクリプトが見つからなければ NULL */
static const char *script_in(const char *arg, const char *end, const char *cwd)
{
    const char *before = arg, *found = arg;
    for (const char *a = arg + strlen(arg) + 1; a < end; before = a, a += strlen(a) + 1) {
        if (!strcmp(before, "-c") || !strcmp(before, "-e") || !strcmp(before, "-m") || !strcmp(before, "--")) return a;
        if (*a == '-') continue;
        if (found_at(cwd, a)) return a;
        if (*before != '-') return NULL;
        found = NULL;  /* -W ignore のように、値を取るオプションの値かもしれない。続きを調べる */
    }
    return found;
}

/* gid が、自分か root だけのグループか。Ubuntu では利用者ごとにグループがあり、ホームのファイルにそのグループの
   書き込み権限が付いていることがある */
static bool private_group(gid_t gid)
{
    static gid_t known = -1;
    static bool alone;
    if (gid == known) return alone;
    known = gid;
    const struct passwd *me = getpwuid(getuid());
    char name[256] = "";
    if (me) snprintf(name, sizeof name, "%s", me->pw_name);
    const struct group *g = getgrgid(gid);
    /* 利用者の一覧に出ない人がいることもある (SSSD など) ので、自分と同じ名前のグループだけを信用する */
    alone = g && (!gid || (*name && !strcmp(g->gr_name, name)));
    for (char **m = g ? g->gr_mem : NULL; m && *m; m++)
        if (strcmp(*m, name) && strcmp(*m, "root")) alone = false;
    setpwent();
    for (const struct passwd *p; alone && (p = getpwent());)
        if (p->pw_gid == gid && p->pw_uid && p->pw_uid != getuid()) alone = false;
    endpwent();
    return alone;
}

/* at を、自分と root のほかは書き換えられないか */
static bool only_ours(const char *at, const struct stat *st)
{
    if (st->st_uid && st->st_uid != getuid()) return false;
    if (S_ISLNK(st->st_mode)) return true;  /* リンクは書き換えられない。替えられるかは、フォルダで決まる */
    /* ACL があると、グループの書き込み権限は、ほかの利用者に許したものかもしれない */
    return !(st->st_mode & S_IWOTH) &&
           !(st->st_mode & S_IWGRP && (!private_group(st->st_gid) || getxattr(at, "system.posix_acl_access", NULL, 0) > 0));
}

/* cwd から見た path にあるものを、ほかの利用者が入れ替えられないか。/tmp などにあるものは、消えた後で同じ名前で作れる。
   上から 1 段ずつたどり、途中のシンボリックリンクと、それが指す先のフォルダもすべて調べる。途中からなくなっていれば、
   なくなったところにほかの利用者が作れないかを調べる */
static bool safe_to_run(const char *cwd, const char *path)
{
    char at[PATH_MAX] = "/", rest[PATH_MAX], next[PATH_MAX], name[PATH_MAX];
    struct stat st;
    if (snprintf(rest, sizeof rest, "%s/%s", *path == '/' ? "" : cwd, path) >= (int)sizeof rest) return false;
    if (stat("/", &st) || !only_ours("/", &st)) return false;
    for (int links = 0;;) {
        char *p = rest + strspn(rest, "/");
        const size_t n = strcspn(p, "/");
        if (!n) return true;
        snprintf(name, sizeof name, "%.*s", (int)n, p);
        memmove(rest, p + n, strlen(p + n) + 1);
        if (!strcmp(name, ".")) continue;
        if (!strcmp(name, "..")) {
            char *slash = strrchr(at, '/');
            slash[slash == at] = 0;
            continue;
        }
        if (snprintf(next, sizeof next, "%s/%s", at[1] ? at : "", name) >= (int)sizeof next) return false;
        if (lstat(next, &st)) return errno == ENOENT || errno == ENAMETOOLONG;
        if (!only_ours(next, &st)) return false;
        if (!S_ISLNK(st.st_mode)) {
            strcpy(at, next);
            continue;
        }
        const ssize_t l = ++links > 40 ? -1 : readlink(next, name, sizeof name - 1);
        if (l <= 0) return false;
        name[l] = 0;
        if (snprintf(next, sizeof next, "%s/%s", name, rest) >= (int)sizeof next) return false;
        strcpy(rest, next);
        if (*name == '/') strcpy(at, "/");
    }
}

/* cwd にある path が、ほかの利用者に入れ替えられないか。なければ真 */
static bool safe_if_there(const char *cwd, const char *path)
{
    char at[PATH_MAX];
    struct stat st;
    if (snprintf(at, sizeof at, "%s/%s", cwd, path) >= (int)sizeof at) return false;
    return lstat(at, &st) || safe_to_run(cwd, path);
}

/* word (長さ n) が、python3 -m の後ろのモジュールの名前だとして、作業ディレクトリにあるファイルを調べる。
   -mapp のように続けて書いたものも見る。a.b なら、a/__init__.py と a/b.py など */
static bool safe_module(const char *cwd, const char *word, int n)
{
    static const char *const form[] = {"%s", "%s.py", "%s/__init__.py", "%s/__main__.py",
                                       "%s.pyc", "%s/__init__.pyc", "%s/__main__.pyc", "%s/__pycache__"};
    const char *m = n > 1 && *word == '-' && word[1] != '-' ? memchr(word, 'm', n) : NULL;
    if (m) n -= m + 1 - word, word = m + 1;
    char name[512], path[600];
    if (n < 1 || n >= (int)sizeof name || memchr(word, '/', n) || *word == '-' || *word == '.') return true;
    for (int i = 0; i <= n; i++) {
        name[i] = i == n || word[i] == '.' ? 0 : word[i];
        if (name[i]) continue;
        if (!safe_if_there(cwd, "__pycache__")) return false;
        for (size_t k = 0; k < sizeof form / sizeof *form; k++) {
            snprintf(path, sizeof path, form[k], name);
            if (!safe_if_there(cwd, path)) return false;
        }
        name[i] = '/';
    }
    return true;
}

/* v が URL か。mailto: と magnet: も含める */
static bool is_url(const char *v)
{
    size_t n = 0;
    while (isalnum((unsigned char)v[n]) || (n && v[n] && strchr("+-.", v[n]))) n++;
    return n && !v[strcspn(v, " \t")] && (!strncmp(v + n, "://", 3) || !strncmp(v, "mailto:", 7) || !strncmp(v, "magnet:", 7));
}

/* v が、実行してみないと何を指すか分からないシェルの文か (cd で場所を変える、変数を使うなど)。1 つのコマンドと引数を空白で
   区切っただけのものは、語に分ければ調べられるので偽 */
static bool shell_code(const char *v)
{
    const bool spaced = v[strcspn(v, " \t")], path = strchr(v, '/');
    const bool url = is_url(v);
    if (strpbrk(v, "$`\n\r") || (!url && strpbrk(v, ";|&<>()"))) return true;
    /* 引用符を外すと、分けた語とは別の名前になる。C:\\ で始まるものは、Wine で動くアプリのパス */
    const bool wine = isalpha((unsigned char)*v) && v[1] == ':' && v[2] == '\\';
    if ((path || spaced) && (strpbrk(v, "'\"") || (strchr(v, '\\') && !wine))) return true;
    if (url) return false;
    if (path && strpbrk(v, "*?[")) return true;
    for (const char *p = v; (p = strchr(p, '~')); p++)
        if (p == v || strchr(" \t=:", p[-1])) return true;  /* ホームか、ほかの利用者のホーム */
    return false;
}

/* path が /dev にあるデバイスか。ほかの利用者は、入れ替えたり作ったりできない */
static bool device(const char *path)
{
    struct stat st;
    return !strncmp(path, "/dev/", 5) && !strstr(path, "..") && strncmp(path, "/dev/shm", 8) && strncmp(path, "/dev/mqueue", 11) &&
           !stat(path, &st) && !S_ISREG(st.st_mode) && !S_ISDIR(st.st_mode);
}

/* オプション v に続けて書いた、cwd にあるファイルかフォルダ (-Ilib の lib など)。オプションの名前の長さは分からないので、
   どこから始まるかをすべて試す。なければ NULL。from は、探し始めるところ */
static const char *attached(const char *cwd, const char *v, const char *from)
{
    if (*v != '-') return NULL;
    for (const char *p = from ? from + 1 : v + 1; *p; p++)
        if (*p != '/' && *p != '.' && found_at(cwd, p)) return p;
        else if (*p == '.' && p[strspn(p, "./")] && found_at(cwd, p)) return p;
    return NULL;
}

/* 引数 v を渡して開き直しても、ほかの利用者が用意したものを実行しないか。どのプログラムが何を実行するかは決めきれない
   (java -jar app.jar など) ので、文書かもしれないものも含めて、引数にあるパスをすべて調べる */
static const char gap[] = " \t'\"`;|&<>(){}=,:";  /* 引数を語に分けるところ */

static bool safe_argument(const char *cwd, const char *v)
{
    char at[PATH_MAX];
    if (*v && *v != '/' && !safe_if_there(cwd, v)) return false;  /* -- の後ろの -app.py のような名前も調べる */
    for (const char *p = NULL; (p = attached(cwd, v, p));)
        if (!safe_to_run(cwd, p)) return false;
    const char *eq = *v == '-' ? strchr(v, '=') : NULL;
    if (eq) v = eq + 1;
    /* 端末の -e の後ろの「sh /tmp/x」や、java -cp の「a.jar:/tmp/b.jar」など。名前に空白などのあるファイルとは
       区別する */
    if (v[strcspn(v, gap)] || v[strcspn(v, "$\\\n\r*?[~")]) {
        if (found_at(cwd, v)) return safe_to_run(cwd, v);
        if (shell_code(v)) return false;
        const bool url = is_url(v);
        for (const char *p = v; *(p += strspn(p, gap)); p += strcspn(p, gap)) {
            const int n = strcspn(p, gap);
            if (!safe_module(cwd, p, n)) return false;
            if (snprintf(at, sizeof at, "%.*s", n, p) >= (int)sizeof at) return false;
            if (device(at)) continue;
            if (!url && (p[n] || p != v) ? !safe_argument(cwd, at) : !safe_to_run(cwd, at)) return false;  /* 語も、引数と同じように調べる */
        }
    }
    if (!eq && *v == '-') {  /* -I/tmp/lib のように、続けて書いたもの */
        const char *p = strchr(v, '/');
        return !p || (safe_to_run(cwd, p) && (p == v + 2 || !v[1] || safe_to_run(cwd, v + 2)));  /* -Ilib/x は lib/x かもしれない */
    }
    if (!*v || is_url(v)) return true;
    if (snprintf(at, sizeof at, "%s%s%s", *v == '/' ? "" : cwd, *v == '/' ? "" : "/", v) >= (int)sizeof at) return !strchr(v, '/');
    return device(at) || safe_to_run(cwd, v);
}

static char subject[256];  /* 最後に command_of で調べたプログラムかスクリプトのファイル名 */

/* 引数 a を分けた語のどれかが、cwd にあるものの名前か (「sh app.sh」など) */
static bool names_here(const char *cwd, const char *a)
{
    char at[PATH_MAX];
    for (const char *p = a; *(p += strspn(p, gap)); p += strcspn(p, gap))
        if (*p != '/' && snprintf(at, sizeof at, "%.*s", (int)strcspn(p, gap), p) < (int)sizeof at && found_at(cwd, at)) return true;
    return false;
}

/* cwd で path を実行しても、ほかの利用者が用意したものを実行しないか。arg から end までは 1 つ目からの引数、body はスクリプト
   (なければ arg)。プログラム、スクリプト、引数にあるファイル (xterm -e ./script など) を調べる */
static bool safe_command(const char *cwd, const char *path, const char *arg, const char *end, bool runs_script, const char *body)
{
    /* 作業ディレクトリにあるものを、引数に書かずに読み込むアプリもある (python3 -m app など) */
    if (!safe_to_run(cwd, ".") || !safe_to_run(cwd, path)) return false;
    if (body != arg && found_at(cwd, body) && !safe_to_run(cwd, body)) return false;
    bool script = false;
    for (const char *a = arg + strlen(arg) + 1; a < end; a += strlen(a) + 1) {
        if (!safe_argument(cwd, a) || ((runs_script || script) && !safe_module(cwd, a, strlen(a)))) return false;
        script |= interpreter(a);
    }
    return true;
}

/* quote で書いたものを 1 つ読んで out に入れ、その後ろに進む。書き方が違えば false */
static bool unquote(const char **p, char **out)
{
    const char *s = *p;
    char *o = *out;
    if (*s++ != '\'') return false;
    for (;; s++) {
        if (!*s) return false;
        if (*s != '\'') *o++ = *s;
        else if (!strncmp(s, "'\\''", 4)) *o++ = '\'', s += 3;
        else break;
    }
    *o++ = 0;
    *p = s + 1;
    *out = o;
    return true;
}

static bool after(const char **p, const char *word)
{
    const size_t n = strlen(word);
    if (strncmp(*p, word, n)) return false;
    *p += n;
    return true;
}

/* 付属アプリのうち、引数を実行するのはコンソールだけ */
static bool safe_own(const char *cwd, const char *name, const char *what)
{
    return strcmp(name, "console") || (safe_to_run(cwd, ".") && safe_argument(cwd, what));
}

/* own_command が書いたもので、いま実行してよいか */
static bool own_form(const char *p, char *out)
{
    const char *const cwd = out;
    if (after(&p, "cd ") && !(unquote(&p, &out) && *cwd == '/' && after(&p, " 2>/dev/null && "))) return false;
    if (!after(&p, "exec \"$SXW_SELF\"")) return false;
    const char *const app = out;
    int n = 0;
    for (; *p; n++)
        if (!after(&p, " ") || !unquote(&p, &out)) return false;
    if (n < 2 || (strcmp(app, "-app") && strcmp(app, "--app"))) return false;
    const char *name = app + strlen(app) + 1;
    return n < 3 || safe_own(app == cwd ? "/" : cwd, name, name + strlen(name) + 1);
}

/* 登録したコマンドを、いま実行してよいか。command_of と own_command が書くとおりのもので、登録した後でほかの利用者が
   書き換えられるようになっていないこと。壊れた行の、ほかのシェルの文は実行しない */
static bool may_run(const char *cmd)
{
    static const char name[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-";
    const char *p = cmd;
    if (after(&p, "exec \"$SXW_SELF\" -app ")) return *p && !p[strspn(p, "abcdefghijklmnopqrstuvwxyz")];
    if (after(&p, "exec snap run ") || after(&p, "exec flatpak run ")) return *p && *p != '-' && !p[strspn(p, name)];
    if (!strcmp(cmd, "exec gnome-terminal")) return true;
    char *words = malloc(strlen(cmd) + 1), *out = words, real[PATH_MAX];
    if (words && own_form(cmd, words)) return free(words), true;
    bool ok = words && after(&p, "cd ") && unquote(&p, &out) && *words == '/' && after(&p, " 2>/dev/null && ");
    if (ok) {
        const char *const cwd = words, *const arg = out;
        after(&p, "export " EACH "=$$ && ");
        ok = after(&p, "exec");
        do ok = ok && after(&p, " ") && unquote(&p, &out);
        while (ok && *p);
        if (ok && *arg == '/') {
            const bool runs_script = interpreter(arg) || (realpath(arg, real) && interpreter(real));
            const char *body = runs_script ? script_in(arg, out, cwd) : arg;
            ok = body && safe_command(cwd, arg, arg, out, runs_script, body);
        } else ok = false;
    }
    free(words);
    return ok;
}

/* pid のプロセスのコマンドを書く。1 回の実行で 1 つのウィンドウしか開かないものは、each を真にする */
static bool command_of(FILE *out, long pid, bool *each)
{
    char arg[65536], cwd[4096];
    *subject = 0;
    if (packaged(out, pid)) return ftell(out) > 0;
    size_t n = contents(pid, "cmdline", arg, sizeof arg);
    if (!n || memchr(arg, '\n', n)) return false;
    /* gnome-terminal のウィンドウは、D-Bus から起動されるサーバーが開いている */
    const char *base = strrchr(arg, '/');
    if (!strcmp(base ? base + 1 : arg, "gnome-terminal-server")) {
        fputs("exec gnome-terminal", out);
        snprintf(subject, sizeof subject, "gnome-terminal");
        *each = true;
        return true;
    }
    /* 引数に相対パスがあってもよいように、同じディレクトリで実行する。分からないか、なくなっていれば、別のファイルを
       使わないように、実行しない */
    struct stat own, st;
    char link[64];
    snprintf(link, sizeof link, "/proc/%ld/cwd", pid);
    if (!link_of(pid, "cwd", cwd, sizeof cwd) || strchr(cwd, '\n') || stat(link, &own) || stat(cwd, &st) ||
        st.st_dev != own.st_dev || st.st_ino != own.st_ino)  /* 消えたものは「名前 (deleted)」になる */
        return false;
    char path[4096];
    if (!program(pid, arg, cwd, path, sizeof path) || strchr(path, '\n')) return false;
    char *second = arg + strlen(arg) + 1, exe[4096];
    link_of(pid, "exe", exe, sizeof exe);
    const bool runs_script = interpreter(arg) || interpreter(exe);  /* 別名で実行していることもある */
    const char *body = arg;
    if (runs_script && !(body = script_in(arg, arg + n, cwd))) return false;
    /* 作業ディレクトリが変わっていると、同じ名前の別のファイルを実行することがある。1 つ目の引数が絶対パスのスクリプトなら
       関係ない。オプションの後ろは、どれがスクリプトかを決められない (perl -I /opt/lib app.pl など) */
    bool here = runs_script && second < arg + n && *second != '/';
    /* スクリプトの後ろの引数やほかのアプリでも、相対パスらしいものがあれば、同じように確かめる */
    for (const char *a = second; a < arg + n; a += strlen(a) + 1) {
        const char *eq = *a == '-' ? strchr(a, '=') : NULL, *v = eq ? eq + 1 : a;
        here |= *v && *v != '/' && !strstr(v, "://") && (strchr(v, '/') || found_at(cwd, v) || attached(cwd, a, NULL) || names_here(cwd, v));
    }
    if (here && !never_moved(pid, &own)) return false;
    if (!safe_command(cwd, path, arg, arg + n, runs_script, body)) return false;
    const char *subj = body, *slash = strrchr(subj, '/');
    if (slash) subj = slash + 1;
    if (strlen(subj) < sizeof subject) strcpy(subject, subj);  /* 長いものは、ファイルの名前ではなくプログラムの文 */
    /* D-Bus から起動されたもの。付けたままだと、ウィンドウを開かない。ほかの引数の値と間違えないように、
       「コマンド --gapplication-service」か「python3 コマンド --gapplication-service」だけを扱う */
    const char *last = body + strlen(body) + 1;
    const char *service = last + strlen("--gapplication-service") + 1 == arg + n && !strcmp(last, "--gapplication-service")
                          ? last : NULL;
    *each = service || opened_each(pid);
    fputs("cd ", out);
    quote(out, cwd);
    fputs(" 2>/dev/null && ", out);
    if (*each) fputs("export " EACH "=$$ && ", out);
    fputs("exec", out);
    for (char *a = arg; a < arg + n; a += strlen(a) + 1) {
        if (a == service) continue;
        fputc(' ', out);
        quote(out, a == arg ? path : a);
    }
    return true;
}

/* w のプロセスとして X サーバーが答える番号。分からなければ 0 */
static long reported_pid(Window w)
{
    XResClientIdSpec spec = {.client = w, .mask = XRES_CLIENT_ID_PID_MASK};
    XResClientIdValue *v = NULL;
    long n = 0, pid = 0;
    if (XResQueryClientIds(dpy, 1, &spec, &n, &v) != Success) return 0;
    for (long i = 0; i < n; i++)
        if (XResGetClientIdType(&v[i]) == XRES_CLIENT_ID_PID) pid = XResGetClientPid(&v[i]);
    XResClientIdsDestroy(n, v);
    return pid;
}

/* 付属アプリのコマンド。-app から後ろだけを使う */
static bool own_command(FILE *out, long pid)
{
    char arg[65536], cwd[4096];
    size_t n = contents(pid, "cmdline", arg, sizeof arg);
    char *a = arg;
    if (memchr(arg, '\n', n)) return false;
    while (a < arg + n && strcmp(a, "-app") && strcmp(a, "--app")) a += strlen(a) + 1;
    if (a >= arg + n) return false;
    char *name = a + strlen(a) + 1;
    const char *what = name < arg + n ? name + strlen(name) + 1 : arg + n;
    if (what < arg + n && (*what != '/' || !strcmp(name, "console"))) {  /* ファイル名などが続く。相対パスのことがある */
        if (!link_of(pid, "cwd", cwd, sizeof cwd) || strchr(cwd, '\n') || !safe_own(cwd, name, what)) return false;
        fputs("cd ", out);
        quote(out, cwd);
        fputs(" 2>/dev/null && ", out);
    }
    fputs("exec \"$SXW_SELF\"", out);
    for (; a < arg + n; a += strlen(a) + 1) {
        fputc(' ', out);
        quote(out, a);
    }
    return true;
}

/* X-Resource 拡張で、ウィンドウのプロセスを調べられるか。X サーバーがほかのコンピュータやコンテナで動いていると、
   番号は、ここの別のプロセスのものになってしまう。自分のウィンドウを尋ねて、自分の番号が返るかで見分ける */
static bool knows_pids(void)
{
    static int known = -1;
    int major, minor;
    if (known >= 0) return known;
    known = XResQueryVersion(dpy, &major, &minor) && (major > 1 || minor >= 2);
    if (known) {
        Window w = XCreateSimpleWindow(dpy, root, -10, -10, 1, 1, 0, 0, 0);
        known = reported_pid(w) == getpid();
        XDestroyWindow(dpy, w);
    }
    return known;
}

/* ウィンドウを開いた、本人のプロセス。このマシンで動いていなければ 0。WM_COMMAND や _NET_WM_PID はアプリが何とでも
   書けるので使わず、X サーバーに聞く */
static long pid_of(Window w)
{
    if (!knows_pids()) return 0;
    /* ssh -X で開いたものは、X サーバーからは手元の ssh に見える */
    char here[256] = "";
    XTextProperty t = {0};
    gethostname(here, sizeof here - 1);
    if (XGetWMClientMachine(dpy, w, &t) && t.value) {
        const char *there = (const char *)t.value;
        const size_t l = strcspn(there, "."), m = strcspn(here, ".");
        /* ドメインまで比べる。片方が短い名前だけなら、短い名前どうしで比べる */
        const bool far = there[l] && here[m] ? strcasecmp(there, here) : l != m || strncasecmp(there, here, l);
        XFree(t.value);
        if (far) return 0;
    }
    const long pid = reported_pid(w);
    char p[64];
    struct stat st;
    snprintf(p, sizeof p, "/proc/%ld", pid);
    if (pid <= 0 || stat(p, &st) || st.st_uid != getuid()) return 0;
    /* WM_CLIENT_MACHINE を付けないアプリもある。ssh は自分ではウィンドウを開かない */
    char exe[4096];
    const char *base = link_of(pid, "exe", exe, sizeof exe) ? strrchr(exe, '/') : NULL;
    return base && (!strcmp(base, "/ssh") || !strcmp(base, "/dbclient")) ? 0 : pid;
}

/* pid が s-x-window の付属アプリか。動いている間に s-x-window が更新されていても見分ける */
static bool bundled(long pid)
{
    static const char gone[] = " (deleted)";
    char exe[2][4096];
    for (int i = 0; i < 2; i++) {
        if (!link_of(i ? getpid() : pid, "exe", exe[i], sizeof exe[i])) return false;
        const size_t n = strlen(exe[i]), l = sizeof gone - 1;
        if (n > l && !strcmp(exe[i] + n - l, gone)) exe[i][n - l] = 0;
    }
    return !strcmp(exe[0], exe[1]);
}

/* w を開いたのが付属アプリか */
bool session_bundled(Window w)
{
    trap_errors();
    const long pid = pid_of(w);
    untrap_errors();
    return pid && bundled(pid);
}

/* ウィンドウを開いたコマンド。同じプロセスの 2 つ目からのウィンドウには書かない。分からなければ false。
   group には、同じプロセスのウィンドウに共通の番号を入れる */
static bool write_command(FILE *f, Window w, const XClassHint *ch, long *pids, int *npids, int *group)
{
    long pid = pid_of(w);
    if (!pid) return false;
    *group = pid;
    for (int i = 0; i < *npids; i++)
        if (pids[i] == pid) return true;
    if (!strcmp(ch->res_class, "S-x-window") && bundled(pid)) {  /* 付属アプリ。倍率や置き場所が変わっていてもよいように書く */
        if (!own_command(f, pid)) return false;
    } else {
        bool each = false;
        if (!command_of(f, pid, &each)) return false;
        if (each) {  /* ウィンドウごとにコマンドが要る */
            *group = 0;
            return true;
        }
    }
    pids[(*npids)++] = pid;
    return true;
}

/* 設定ファイルの startup で実行したプロセス。次もまた実行するので、そのウィンドウは登録しない。登録すると、
   ログインのたびに 1 つずつ増える。再起動しても忘れないように、環境変数で引き継ぐ */
static pid_t *startup;
static int nstartup;

/* D-Bus から起動されるアプリは、startup の gtk-launch などから開いても、startup のプロセスの子にならない。始めてから
   しばらくの間に開いたものは、startup から開いたことにする。再起動しても分かるように、ウィンドウに付けておく */
#define STARTUP_FOR 30000
#define STARTUP_MARK "_SXW_FROM_STARTUP"
static long long startup_until;

void session_startup(pid_t pid)
{
    pid_t *p = pid > 0 ? realloc(startup, (nstartup + 1) * sizeof *p) : NULL;
    if (!p) return;
    startup = p;
    startup[nstartup++] = pid;
    if (!startup_until) startup_until = now_ms() + STARTUP_FOR;
}

void session_carry(bool out)
{
    if (out) {
        char *s = NULL;
        size_t n = 0;
        FILE *f = open_memstream(&s, &n);
        if (f) fprintf(f, "%lld ", startup_until);  /* 再起動しても、30 秒を数え直さない */
        for (int i = 0; f && i < nstartup; i++) fprintf(f, "%d ", (int)startup[i]);
        if (f) fclose(f);
        if (s) setenv("SXW_STARTUP", s, 1);
        free(s);
        return;
    }
    const char *s = getenv("SXW_RESTARTED") ? getenv("SXW_STARTUP") : NULL;
    if (s) {
        char *end;
        startup_until = strtoll(s, &end, 10);
        s = end + (*end == ' ');
    }
    for (char *end; s && *s; s = end + (*end == ' ')) {
        long pid = strtol(s, &end, 10);
        if (end == s) break;
        session_startup(pid);
    }
    unsetenv("SXW_STARTUP");
}

/* 親のプロセスと、制御端末 (なければ 0) */
static bool status_of(pid_t pid, int *parent, int *tty)
{
    char s[1024], state;
    if (pid <= 0 || !contents(pid, "stat", s, sizeof s)) return false;
    const char *p = strrchr(s, ')');  /* 名前には括弧や空白も入る */
    return p && sscanf(p + 1, " %c %d %*d %*d %d", &state, parent, tty) == 3;
}

/* leader のプロセスを、s-x-window が spawn で実行したか */
static bool spawned(pid_t leader)
{
    int parent, tty;
    return status_of(leader, &parent, &tty) && parent == getpid();
}

static bool has_terminal(pid_t pid)
{
    int parent, tty;
    return status_of(pid, &parent, &tty) && tty;
}

static bool from_startup(Window w)
{
    const long pid = pid_of(w);
    /* setsid などでセッションを分けたものは、環境変数で見分ける。startup の端末から自分で開いたものにも引き継がれるが、
       それには制御端末がある */
    if (pid && has_env(pid, SESSION_FROM "=1") && !has_terminal(pid)) return true;
    unsigned long n;
    long *mark = get_prop(w, XInternAtom(dpy, STARTUP_MARK, False), XA_CARDINAL, &n);
    if (mark) return XFree(mark), true;
    const pid_t leader = pid ? getsid(pid) : -1;  /* spawn は、コマンドごとにセッションを分ける */
    for (int i = 0; leader > 0 && i < nstartup; i++)
        if (startup[i] == leader) return true;
    return false;
}

/* path のファイル名が word (長さ l) か。gnome-terminal.wrapper のように、後ろに「.」が続いてもよい */
static bool same_name(const char *path, const char *word, size_t l)
{
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    return !strncmp(base, word, l) && (!base[l] || base[l] == '.');
}

/* x-terminal-emulator のような別名を、PATH とシンボリックリンクをたどって実際のファイルにする */
static bool resolve(const char *name, char *real)
{
    char path[4096];
    if (strchr(name, '/')) return realpath(name, real);
    const char *dirs = getenv("PATH");
    for (const char *p = dirs ? dirs : ""; *p; p += *p == ':') {
        const size_t l = strcspn(p, ":");
        const int n = snprintf(path, sizeof path, "%.*s/%s", (int)l, p, name);
        p += l;
        if (l && n < (int)sizeof path && !access(path, X_OK) && realpath(path, real)) return true;
    }
    return false;
}

/* .desktop ファイルの Exec。name は、gtk-launch に渡す名前か、ファイルの場所 */
static bool exec_of(const char *name, char *out, size_t size)
{
    char at[4096], line[4096], dirs[8192];
    const char *home = getenv("HOME"), *own = getenv("XDG_DATA_HOME"), *all = getenv("XDG_DATA_DIRS");
    const size_t l = strlen(name);
    const char *ext = l > 8 && !strcmp(name + l - 8, ".desktop") ? "" : ".desktop";
    snprintf(dirs, sizeof dirs, "%s%s:%s", own && *own ? own : home ? home : "", own && *own ? "" : "/.local/share",
             all && *all ? all : "/usr/local/share:/usr/share");
    FILE *f = NULL;
    if (strchr(name, '/')) f = open_file(name);
    for (char *rest = dirs, *d; !strchr(name, '/') && !f && (d = strsep(&rest, ":"));)
        if (*d && snprintf(at, sizeof at, "%s/applications/%s%s", d, name, ext) < (int)sizeof at) f = open_file(at);
    bool in = false, ok = false;
    while (f && !ok && fgets(line, sizeof line, f)) {
        if (*line == '[') in = !strncmp(line, "[Desktop Entry]", 15);
        if (!in || strncmp(line, "Exec", 4)) continue;
        const char *p = line + 4 + strspn(line + 4, " \t");
        if (*p++ != '=') continue;
        ok = snprintf(out, size, "%.*s", (int)strcspn(p, "\n"), p) < (int)size;
    }
    if (f) fclose(f);
    return ok;
}

/* cmd の中で、word という名前のプログラムを実行しているか */
static bool runs(const char *cmd, const char *word, bool entry)
{
    const size_t l = strlen(word);
    bool program = true, after = false;  /* 次の語が、引数ではなくプログラム。ほかのプログラムを実行するものの後ろ */
    bool launch = false, gio = false;    /* 次の語が、.desktop ファイル。gio の後ろ */
    for (const char *s = cmd; *s;) {
        char w[1024], real[PATH_MAX], exec[4096];
        const size_t n = strcspn(s, " \t'\";&|()");
        if (n && n < sizeof w) {
            memcpy(w, s, n);
            w[n] = 0;
            const char *base = strrchr(w, '/');
            base = base ? base + 1 : w;
            if (gio) {
                gio = false;
                launch = !strcmp(w, "launch");
            } else if (launch && *w != '-') {
                launch = false;
                if (!entry && exec_of(w, exec, sizeof exec) && runs(exec, word, true)) return true;
            } else if (program) {
                const bool found = resolve(w, real);
                if (same_name(w, word, l) || (found && same_name(real, word, l))) return true;
                /* 後ろに書いたプログラムを実行するものなら、その後ろも見る。間にはオプションとその値がある */
                static const char *const pass[] = {
                    "exec", "env", "nohup", "setsid", "nice", "ionice", "timeout", "systemd-run", "dbus-launch", "dbus-run-session",
                    "sh", "bash", "dash", "command", "time", "if", "then", "else", "do", "while", "until", "!", "{"};
                bool runner = interpreter(w);
                for (size_t k = 0; k < sizeof pass / sizeof *pass; k++)
                    if (!strcmp(base, pass[k])) runner = true;
                after |= runner;
                launch = !strcmp(base, "gtk-launch");
                gio = !strcmp(base, "gio");
                program = !launch && !gio && (runner || *w == '-' || strchr(w, '=') || (after && !found));
            }
        }
        s += n;
        if (*s && strchr(";&|(", *s)) program = true, after = launch = gio = false;
        if (*s) s++;
    }
    return false;
}

/* D-Bus から起動されるアプリは、startup のプロセスとは別のプロセスがウィンドウを開く。cmd のプログラムが、
   startup のどれかに書いてあれば true */
static bool named_in_startup(void)
{
    for (int i = 0; *subject && i < conf.startup.n; i++)
        if (runs(conf.startup.item[i].cmd, subject, false)) return true;
    return false;
}

static bool running(pid_t pid)
{
    char s[1024];
    const char *p = contents(pid, "stat", s, sizeof s) ? strrchr(s, ')') : NULL;
    return p && p[1] == ' ' && p[2] != 'Z' && p[2] != 'X';
}

/* 登録した画面のために spawn で実行したプロセス from か、そこから起動したものか */
static bool came_from(long pid, pid_t from)
{
    char mark[64];
    snprintf(mark, sizeof mark, OPENED "=%d", (int)from);
    return from > 0 && (getsid(pid) == from || has_env(pid, mark));
}

/* 1 つのウィンドウを 1 行で書く。x y 幅 高さ 最大化 プロセスの番号、名前、クラス、コマンド */
static void write_client(FILE *out, const Client *c, long *pids, int *npids)
{
    if (c->unmanaged_type || c->dialog || c->transient_for) return;
    XClassHint ch = {0};
    char *cmd = NULL;
    size_t n = 0;
    int group = 0;
    const int before = *npids;
    FILE *f = open_memstream(&cmd, &n);
    if (!f) return;
    trap_errors();
    bool ok = !from_startup(c->win) && XGetClassHint(dpy, c->win, &ch) && ch.res_name && ch.res_class &&
              !strpbrk(ch.res_name, "\t\n") && !strpbrk(ch.res_class, "\t\n") &&
              write_command(f, c->win, &ch, pids, npids, &group);
    if (untrap_errors()) ok = false;  /* 調べている間に閉じた */
    fclose(f);
    if (n >= 127 * 1024) ok = false;  /* 1 つの引数に入る長さの上限を超えると、sh -c で実行できない */
    if (ok && !group && *cmd && named_in_startup()) ok = false;
    if (!ok) *npids = before;  /* 同じプロセスのほかのウィンドウに、コマンドを書けるように */
    Rect r = c->maximized ? c->saved : c->fullscreen ? c->normal : (Rect){c->x, c->y, c->w, c->h};
    if (c->maximized && (c->fullscreen ? c->normal_filled : c->filled)) {
        /* 広げる前と違うモニターに広げてあれば、そちらの同じところに移して書く。開き直すとき、位置から広げる先を決める */
        const Rect from = monitor_at(r.x + r.w / 2, r.y + r.h / 2), to = c->home;
        if (memcmp(&from, &to, sizeof to)) {
            if (r.w > to.w) r.w = to.w;  /* 大きすぎると、中央がほかのモニターに入る */
            if (r.h > to.h) r.h = to.h;
            r.x += to.x - from.x;
            r.y += to.y - from.y;
            if (r.x > to.x + to.w - r.w) r.x = to.x + to.w - r.w;
            if (r.y > to.y + to.h - r.h) r.y = to.y + to.h - r.h;
            if (r.x < to.x) r.x = to.x;
            if (r.y < to.y) r.y = to.y;
        }
    }
    if (ok) fprintf(out, "%d %d %d %d %d %d\t%s\t%s\t%s\n", r.x, r.y, r.w, r.h, c->maximized, group, ch.res_name,
                    ch.res_class, cmd);
    if (ch.res_name) XFree(ch.res_name);
    if (ch.res_class) XFree(ch.res_class);
    free(cmd);
}

/* 同じプロセスのウィンドウどうしは、開いた順に書く。次も同じ順に開くので、位置を取り違えない。
   list は、書く順と逆に並んでいる */
static void order_by_opening(const Client **list, int n)
{
    long *pid = malloc((n + 1) * sizeof *pid);
    if (!pid) return;
    trap_errors();
    for (int i = 0; i < n; i++) pid[i] = reported_pid(list[i]->win);
    untrap_errors();
    for (int i = 0; i < n; i++)
        for (int j = i + 1; j < n; j++)
            if (pid[i] && pid[i] == pid[j] && list[i]->serial < list[j]->serial) {
                const Client *c = list[i];
                list[i] = list[j];
                list[j] = c;
            }
    free(pid);
}

/* ウィンドウごとにコマンドを書くアプリ (group がない) で、s のために開いたのに、WM_CLASS が変わっていて照らし合わせられなかった
   ウィンドウがあるか。1 つのウィンドウは、1 つの登録にだけ数える */
static bool renamed(const Saved *s, const Client **list, int n, bool *used)
{
    for (int i = 0; i < n; i++) {
        const Client *c = list[i];
        if (used[i] || c->unmanaged_type || c->dialog || c->transient_for || was_placed(c->win)) continue;
        const long pid = pid_of(c->win);
        bool ours = pid && s->server == pid;
        for (int k = 0; pid && !ours && k < nwaiting; k++)
            ours = !waiting[k].group && !strcmp(waiting[k].opener, s->opener) && came_from(pid, waiting[k].pid);
        if (ours) return used[i] = true;
    }
    return false;
}

/* pid のコマンドを、いまも登録してよいか */
static bool still_safe(long pid)
{
    char *cmd = NULL;
    size_t n = 0;
    bool each;
    FILE *f = open_memstream(&cmd, &n);
    const bool ok = f && (bundled(pid) || command_of(f, pid, &each));
    if (f) fclose(f);
    free(cmd);
    return ok;
}

bool session_save(void)
{
    if (!knows_pids()) {  /* 何も登録できない。前に登録したものを残す */
        static bool told;
        if (!told) fputs("s-x-window: X サーバーからウィンドウのプロセスを調べられないので、画面を登録できない\n", stderr);
        told = true;
        return false;
    }
    int n = 0, npids = 0;
    for (Client *c = clients; c; c = c->next) n++;
    const Client **list = malloc((n + 1) * sizeof *list);
    long *pids = malloc((n + nwaiting + 1) * sizeof *pids);
    char *data = NULL;
    size_t len = 0;
    FILE *f = open_memstream(&data, &len);
    if (list && pids && f) {
        int i = 0;
        for (Client *c = clients; c; c = c->next) list[i++] = c;
        order_by_opening(list, n);
        while (i-- > 0) write_client(f, list[i], pids, &npids);  /* 後ろのものから開き直す */
        /* 開き直している途中なら、まだ開いていないものも残す。同じ種類のものは前から順に開いているので、後ろに書けば順番が変わらない */
        bool *used = calloc(n + 1, 1);
        for (int k = 0; still_opening() && k < nwaiting; k++) {
            const Saved *s = &waiting[k];
            if (used && !s->group && renamed(s, list, n, used)) continue;
            if (s->owner && !running(s->owner)) continue;  /* 残りを開く前に、アプリが終わった */
            /* 同じプロセスのほかのウィンドウを登録していれば、コマンドはそちらに書いてある。番号は、どのプロセスも
               まだ開いていなければ、読んだときに振った負の番号のまま */
            const char *cmd = s->owner ? s->opener : s->cmd;
            long own = s->owner;
            /* 更新などで WM_CLASS が変わったアプリは、開いていても、登録と照らし合わせられない */
            for (int j = 0; !own && s->group && j < npids; j++)
                if (came_from(pids[j], s->pid)) own = pids[j];
            for (int h = 0; !own && s->group && h < nheld; h++) {  /* 頼まれたプロセスがもう開いていて、位置を戻していないだけ */
                const long pid = held[h].group == s->group ? pid_of(held[h].win) : 0;
                for (int j = 0; pid && j < npids; j++)
                    if (pids[j] == pid) own = pid;
            }
            for (int j = 0; own && j < npids; j++)
                if (pids[j] == own) cmd = "";
            /* 開いているウィンドウを登録できなかったアプリ (書き換えられるようになったなど) のコマンドを、前の登録から残さない */
            if (own && *cmd && !still_safe(own)) continue;
            if (own && *cmd) pids[npids++] = own;
            fprintf(f, "%d %d %d %d %d %d\t%s\t%s\t%s\n", s->place.r.x, s->place.r.y, s->place.r.w, s->place.r.h,
                    s->place.maximized, own ? (int)own : s->group, s->name, s->class, cmd);
        }
        free(used);
    }
    bool ok = f && !fclose(f) && list && pids && write_file("screen", data, len);
    if (!ok) perror("s-x-window: 画面を登録できない");
    free(data);
    free(list);
    free(pids);
    return ok;
}

/* w のプロセスが、この s-x-window と同じ実行ファイルで、SESSION_SIGNAL を受け取れるなら、その番号。違えば 0 */
static long same_program(Window w)
{
    char own[4096], other[4096], status[8192];
    long pid = pid_of(w);
    if (!pid || !link_of(getpid(), "exe", own, sizeof own) || !link_of(pid, "exe", other, sizeof other)) return 0;
    /* 動いている間に更新されると、後ろに " (deleted)" が付く */
    for (char *s = own; s; s = s == own ? other : NULL) {
        char *gone = strstr(s, " (deleted)");
        if (gone && !gone[10]) *gone = 0;
    }
    if (strcmp(own, other)) return 0;
    /* 更新する前の版が動いていると、受け取る用意がなく、シグナルで終わってしまう */
    contents(pid, "status", status, sizeof status);
    const char *blocked = strstr(status, "\nSigBlk:");
    return blocked && strtoull(blocked + 8, NULL, 16) >> (SESSION_SIGNAL - 1) & 1 ? pid : 0;
}

static Bool is_reply(Display *d, XEvent *e, XPointer w)
{
    return e->type == ClientMessage && e->xclient.window == *(Window *)w &&
           e->xclient.message_type == XInternAtom(d, SESSION_SAVED, False);
}

/* ダイアログから、ウィンドウマネージャに登録を頼む。X のメッセージはよそのアプリも送れるので、同じ利用者の
   プロセスだけが送れるシグナルを使う。登録できたら 1、できなければ 0、5 秒待っても返事がなければ -1 */
int session_ask(Window w)
{
    char name[16];
    snprintf(name, sizeof name, "WM_S%d", screen);
    Window wm = XGetSelectionOwner(dpy, XInternAtom(dpy, name, False));
    long pid = wm ? same_program(wm) : 0;
    XEvent e;
    while (XCheckIfEvent(dpy, &e, is_reply, (XPointer)&w)) {}  /* 前の求めへの、遅れた返事 */
    if (!pid || sigqueue(pid, SESSION_SIGNAL, (union sigval){.sival_int = (int)w})) return 0;
    for (int i = 0; i < 500; i++) {
        if (XCheckIfEvent(dpy, &e, is_reply, (XPointer)&w)) return e.xclient.data.l[0] != 0;
        usleep(10000);
    }
    return -1;
}

/* session_ask を受けて登録し、w に結果を知らせる */
void session_request(Window w)
{
    XEvent e = {.xclient = {.type = ClientMessage, .window = w, .format = 32}};
    e.xclient.message_type = XInternAtom(dpy, SESSION_SAVED, False);
    e.xclient.data.l[0] = session_save();
    trap_errors();
    XSendEvent(dpy, w, False, NoEventMask, &e);
    untrap_errors();
}

void session_changed(void) { save_at = now_ms() + SAVE_AFTER; }

static bool take(Window w, Place *p);

/* コマンドが終わるのを待っているウィンドウを、照らし合わせ直す */
static void try_held(void)
{
    if (!nheld || now_ms() < next_try) return;
    next_try = now_ms() + 300;
    if (!nwaiting) nheld = 0;
    for (int i = 0; i < nheld; i++) {
        Held *h = &held[i];
        Client *c = client_by_window(h->win);
        Place p;
        bool done = !c;
        if (c) {
            const Rect r = {c->x, c->y, c->w, c->h};
            if (!h->seen) h->at = r, h->seen = true;
            trap_errors();
            done = take(h->win, &p);
            untrap_errors();
            if (done && r.x == h->at.x && r.y == h->at.y && !c->fullscreen) {
                if (c->maximized) client_set_maximized(c, FILL_NONE);
                int cw = c->fixed ? c->w : p.r.w, ch = c->fixed ? c->h : p.r.h;
                client_constrain(c, 0, &cw, &ch);
                client_place(c, p.r.x, p.r.y, cw, ch);
                client_keep_reachable(c);
                client_set_maximized(c, p.maximized);
            }
        }
        if (done) held[i--] = held[--nheld];
    }
}

int session_timeout(void)
{
    long long at = save_at;
    if (nheld && (!at || next_try < at)) at = next_try;
    if (nwaiting && (!at || give_up < at)) at = give_up;
    if (!at) return -1;
    long long t = at - now_ms();
    return t > 0 ? (int)t : 0;
}

void session_tick(void)
{
    if (nwaiting && !still_opening()) session_changed();  /* 開かなかったものを、登録からも除く */
    try_held();
    if (!save_at || now_ms() < save_at) return;
    save_at = 0;
    if (ending) return;
    bool always, at_exit;
    session_settings(&always, &at_exit);
    if (always) session_save();
}

/* 電源を切るときなどは、アプリが先に終わっていくので、いま登録しておく */
void session_ending(void)
{
    session_exit();
    ending = true;
}

/* 電源を切るなどした後で、利用者がまだ使っている。取りやめになったとみて、ふだんの登録に戻る */
void session_goes_on(void)
{
    if (!ending) return;
    ending = false;
    session_changed();
}

static pid_t ending_pid;

void session_ending_by(pid_t pid)
{
    ending_pid = pid;
    if (pid < 0) ending = false;
}

/* 電源を切るなどのコマンドが失敗したら、ふだんの登録に戻る */
void session_reaped(pid_t pid, int status)
{
    if (ending_pid <= 0 || pid != ending_pid) return;
    ending_pid = 0;
    if (!status) return;
    session_goes_on();
}

void session_exit(void)
{
    bool always, at_exit;
    session_settings(&always, &at_exit);
    if ((always || at_exit) && !ending) session_save();
}

/* ---- 開き直す ---- */

/* もう group を割り当てたプロセス */
static pid_t *owner;
static int nowner;

static bool owns(pid_t pid)
{
    for (int i = 0; i < nowner; i++)
        if (owner[i] == pid) return true;
    return false;
}

/* w にあたる記録を取り出す。なければ false。同じ種類のウィンドウが違う順で開いても、取り違えないように、
   同じ group のほかのウィンドウを開いたプロセス、実行したコマンドのプロセス、同じコマンドの順に照らし合わせる */
/* spawn で実行したプロセス pid か、そこから起動したものが、まだ動いているか */
static bool any_left(pid_t pid)
{
    char mark[64];
    bool found = false;
    snprintf(mark, sizeof mark, OPENED "=%d", (int)pid);
    DIR *d = opendir("/proc");
    for (struct dirent *e; d && !found && (e = readdir(d));) {
        const pid_t p = atoi(e->d_name);
        found = p > 0 && running(p) && (getsid(p) == pid || has_env(p, mark));
    }
    if (d) closedir(d);
    return found;
}

/* 開いているウィンドウを g の登録と照らし合わせた、合い方。合うものが多く、足りないものが少ないほど大きい */
static int likeness(int g, long pid)
{
    int score = 0;
    for (int i = 0; i < nwaiting; i++) {
        if (waiting[i].group != g) continue;
        int nth = 0;  /* 同じ種類の何番目か */
        for (int j = 0; j < i; j++)
            nth += waiting[j].group == g && !strcmp(waiting[j].name, waiting[i].name) && !strcmp(waiting[j].class, waiting[i].class);
        bool open = false;
        for (Client *c = clients; c && !open; c = c->next) {
            XClassHint ch = {0};
            if (c->unmanaged_type || c->dialog || c->transient_for || pid_of(c->win) != pid) continue;
            open = XGetClassHint(dpy, c->win, &ch) && ch.res_name && ch.res_class && !strcmp(ch.res_name, waiting[i].name) &&
                   !strcmp(ch.res_class, waiting[i].class) && !nth--;
            if (ch.res_name) XFree(ch.res_name);
            if (ch.res_class) XFree(ch.res_class);
        }
        score += open ? 100 : -1;
    }
    return score;
}

static bool take(Window w, Place *p)
{
    XClassHint ch = {0};
    char *cmd = NULL;
    size_t len = 0;
    int found = -1, best = 0, npids = 0, group;
    int left = 0;
    long pids[1], pid = pid_of(w);
    if (!pid || !XGetClassHint(dpy, w, &ch)) return false;
    pid_t leader = getsid(pid);  /* spawn は、コマンドごとにセッションを分ける */
    FILE *f = open_memstream(&cmd, &len);
    bool known = f && ch.res_name && ch.res_class && write_command(f, w, &ch, pids, &npids, &group);
    if (f) fclose(f);
    /* D-Bus から起動されるアプリなどは、実行したプロセスとは別のプロセスがウィンドウを開くので、コマンドで照らし
       合わせる。設定ファイルの startup やメニューから開いたものは、同じコマンドでも別のもの */
    if (spawned(leader) || (has_env(pid, SESSION_FROM "=1") && !has_terminal(pid))) known = false;
    for (int i = 0; ch.res_name && ch.res_class && i < nwaiting; i++) {
        const Saved *s = &waiting[i];
        if (strcmp(s->name, ch.res_name) || strcmp(s->class, ch.res_class)) continue;
        /* 1 つのプロセスのウィンドウは、1 つの group に入っている。ほかの group の分まで取らない */
        if (s->group && s->owner != pid && owns(pid)) continue;
        int fit = s->owner == pid ? 3 : s->owner ? 0 : came_from(pid, s->pid) ? 2
                  : cmd && !strcmp(s->opener, cmd) && (known || s->server == pid);
        /* 登録した画面のために実行したものが残っていれば、それが開くのを待つ。何も残っていなければ、前から動いている
           プロセスに頼んで終わったのかもしれない。D-Bus から起動されるものは、ほかのプロセスが開くので待たない */
        if (fit == 1 && s->group && s->pid > 0 && any_left(s->pid)) {
            left = s->group;
            continue;
        }
        if (fit > best) best = fit, found = i;
        /* 同じコマンドのプロセスがいくつもあれば、開いているウィンドウがいちばん合うものにする */
        else if (fit == 1 && best == 1 && s->group && s->group != waiting[found].group &&
                 likeness(s->group, pid) > likeness(waiting[found].group, pid))
            found = i;
    }
    for (int i = 0; i < nheld; i++)
        if (held[i].win == w) left = 0;
    if (found < 0 && left && nheld < (int)(sizeof held / sizeof *held)) {
        held[nheld++] = (Held){.win = w, .group = left};
        next_try = now_ms();
    }
    if (found >= 0) {
        note_placed(w);
        *p = waiting[found].place;
        if (waiting[found].group && !owns(pid)) {
            pid_t *q = realloc(owner, (nowner + 1) * sizeof *q);
            if (q) owner = q, owner[nowner++] = pid;
        }
        for (int i = 0; i < nwaiting; i++)
            if (waiting[i].group && waiting[i].group == waiting[found].group) waiting[i].owner = pid;
            /* D-Bus から起動されるアプリは、2 回目からの実行も、初めのプロセスがウィンドウを開く */
            else if (!waiting[i].group && !strcmp(waiting[i].opener, waiting[found].opener)) waiting[i].server = pid;
        forget(found);
    }
    free(cmd);
    if (ch.res_name) XFree(ch.res_name);
    if (ch.res_class) XFree(ch.res_class);
    return found >= 0;
}

/* アプリの更新で WM_CLASS が変わっていて、take で照らし合わせられなかったもの。登録と同じコマンドのプロセスがまだ動いて
   いれば、もう開いていることにして、2 つ目を開かない */
static void already_open(Window w)
{
    XClassHint ch = {0};
    char *cmd = NULL;
    size_t len = 0;
    int npids = 0, group;
    long pids[1], pid = pid_of(w);
    if (!pid || owns(pid) || spawned(getsid(pid)) || (has_env(pid, SESSION_FROM "=1") && !has_terminal(pid))) return;
    if (was_placed(w) || !XGetClassHint(dpy, w, &ch)) return;
    FILE *f = open_memstream(&cmd, &len);
    const bool known = f && ch.res_name && ch.res_class && write_command(f, w, &ch, pids, &npids, &group);
    if (f) fclose(f);
    for (int i = 0; known && cmd && i < nwaiting; i++) {
        const int g = waiting[i].group;
        if (waiting[i].owner || strcmp(waiting[i].opener, cmd)) continue;
        note_placed(w);  /* 登録し直すときに、ほかの登録の分としてもう一度数えないように */
        /* 1 つのプロセスのウィンドウは、もう全部開いている */
        for (int j = nwaiting - 1; j >= 0; j--)
            if (j == i || (g && waiting[j].group == g)) forget(j);
        for (int j = 0; !g && j < nwaiting; j++)  /* 残りも、このプロセスが開くことがある */
            if (!waiting[j].group && !strcmp(waiting[j].opener, cmd)) waiting[j].server = pid;
        pid_t *q = g ? realloc(owner, (nowner + 1) * sizeof *q) : NULL;
        if (q) owner = q, owner[nowner++] = pid;  /* 2 つ目のウィンドウで、同じコマンドのほかの登録まで消さないように */
        break;
    }
    free(cmd);
    if (ch.res_name) XFree(ch.res_name);
    if (ch.res_class) XFree(ch.res_class);
}

void session_restore(void)
{
    char p[4096], *line = NULL;
    size_t cap = 0;
    ssize_t n;
    if (!knows_pids()) return;  /* どれがもう開いているかも、開いたものがどれかも分からない */
    FILE *f = path(p, sizeof p, "screen", false) ? fopen(p, "re") : NULL;
    if (!f) return;
    int last = 0;
    while ((n = getline(&line, &cap, f)) > 0) {
        Saved s = {0};
        int max = 0, at = 0;
        if (line[n - 1] != '\n') break;  /* 途中で切れている。違う引数で実行しない */
        line[n - 1] = 0;
        if (strlen(line) != (size_t)n - 1) continue;  /* 途中に 0 がある。後ろの引数を落としたコマンドを実行しない */
        if (sscanf(line, "%d %d %d %d %d %d%n", &s.place.r.x, &s.place.r.y, &s.place.r.w, &s.place.r.h, &max,
                   &s.group, &at) != 6 ||
            line[at] != '\t')
            continue;
        s.place.maximized = max >= FILL_NONE && max <= FILL_RIGHT ? (Fill)max : FILL_ALL;
        char *rest = line + at + 1, *name = strsep(&rest, "\t"), *class = strsep(&rest, "\t");
        if (!name || !class || !rest) continue;
        if (s.place.r.x < -32767 || s.place.r.x > 32767 || s.place.r.y < -32767 || s.place.r.y > 32767 ||
            s.place.r.w < 1 || s.place.r.w > 32767 || s.place.r.h < 1 || s.place.r.h > 32767)
            continue;
        Saved *q = realloc(waiting, (nwaiting + 1) * sizeof *q);
        if (!q) break;
        waiting = q;
        s.name = strdup(name);
        s.class = strdup(class);
        s.cmd = strdup(rest);
        const char *opener = rest;
        /* いま動いているプロセスの番号や、ほかの group と重ならないように、番号を振り直す */
        s.written = s.group;
        if (s.group) s.group = --last;
        for (int i = 0; s.written && i < nwaiting; i++)
            if (waiting[i].written == s.written) {
                s.group = waiting[i].group;
                if (!*rest) opener = waiting[i].opener;
            }
        s.opener = strdup(opener);
        waiting[nwaiting++] = s;
    }
    free(line);
    fclose(f);
    /* s-x-window だけが異常終了したときなど、もう開いているものは開かない */
    Place unused;
    for (Client *c = clients; c; c = c->next)
        if (!c->unmanaged_type && !c->dialog && !c->transient_for) take(c->win, &unused);
    for (Client *c = clients; c; c = c->next)
        if (!c->unmanaged_type && !c->dialog && !c->transient_for) already_open(c->win);
    for (int i = 0; i < nwaiting; i++) {
        if (!*waiting[i].cmd || waiting[i].owner) continue;
        if (!may_run(waiting[i].cmd)) {
            fprintf(stderr, "s-x-window: 登録した画面のうち、安全に実行できると確かめられないコマンドを飛ばす: %s\n", waiting[i].cmd);
            continue;
        }
        /* 起動した後でセッションを分けるアプリもあるので、環境変数でも見分ける */
        char *cmd = NULL;
        if (asprintf(&cmd, "export " OPENED "=$$; %s", waiting[i].cmd) < 0) continue;
        pid_t pid = waiting[i].pid = spawn(cmd);
        free(cmd);
        for (int j = 0; j < nwaiting; j++)
            if (waiting[i].group && waiting[j].group == waiting[i].group) waiting[j].pid = pid;
    }
    give_up = now_ms() + WAIT_FOR;
}

/* D-Bus から起動されたアプリか */
static bool by_dbus(Window w)
{
    XClassHint ch = {0};
    char *cmd = NULL;
    size_t len = 0;
    int npids = 0, group = -1;
    long pids[1];
    FILE *f = open_memstream(&cmd, &len);
    const bool ok = f && XGetClassHint(dpy, w, &ch) && ch.res_name && ch.res_class && write_command(f, w, &ch, pids, &npids, &group);
    if (f) fclose(f);
    free(cmd);
    if (ch.res_name) XFree(ch.res_name);
    if (ch.res_class) XFree(ch.res_class);
    return ok && !group;
}

bool session_claim(Window w, Place *p)
{
    if (still_opening() && take(w, p)) return true;  /* 後から自分で開いたものまで動かさない */
    if (now_ms() < startup_until && by_dbus(w)) {
        const long one = 1;
        XChangeProperty(dpy, w, XInternAtom(dpy, STARTUP_MARK, False), XA_CARDINAL, 32, PropModeReplace, (unsigned char *)&one, 1);
    }
    return false;
}
