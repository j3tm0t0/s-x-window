/* 拡張子ごとの絵と、開くコマンド。$XDG_CONFIG_HOME/s-x-window/icons/拡張子 に、1 つずつ文字で書く。
   1 行目が「exec コマンド」、続く 30 行が絵 (K、D、L、W、G が 1 ドット) */
#define _GNU_SOURCE
#include "sxw.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char letters[] = "KDLWG";
static const enum color code[] = {K, D, L, W, G};

/* path の途中のディレクトリを作る */
void make_parents(const char *path)
{
    char s[4096];
    snprintf(s, sizeof s, "%s", path);
    for (char *p = s + (*s == '/'); (p = strchr(p, '/')); *p++ = '/') {
        *p = 0;
        mkdir(s, 0777);
    }
}

bool types_dir(char *s, size_t n)
{
    const char *dir = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
    int len = dir && *dir == '/' ? snprintf(s, n, "%s/s-x-window/icons", dir)
              : home && *home == '/' ? snprintf(s, n, "%s/.config/s-x-window/icons", home) : -1;
    return len >= 0 && (size_t)len < n;
}

/* 小文字に直し、先頭の「.」を除く。使えない文字があれば false */
bool type_name(char *out, const char *ext)
{
    if (*ext == '.') ext++;
    size_t n = strlen(ext);
    if (!n || n >= TYPE_NAME) return false;
    for (size_t i = 0; i <= n; i++) {
        unsigned char c = ext[i];
        if (c && !isalnum(c) && !strchr("+-_", c)) return false;
        out[i] = tolower(c);
    }
    return true;
}

/* ファイルの名前から拡張子を取り出す。なければ NULL */
const char *type_of(const char *file)
{
    const char *p = strrchr(file, '.');
    return p && p != file && p[1] ? p + 1 : NULL;
}

static bool path_of(char *s, size_t n, const char *ext)
{
    char dir[4000], name[TYPE_NAME];
    return type_name(name, ext) && types_dir(dir, sizeof dir) && snprintf(s, n, "%s/%s", dir, name) < (int)n;
}

bool type_load(const char *ext, Type *t)
{
    char p[4096], line[TYPE_COMMAND + 16];
    if (!path_of(p, sizeof p, ext)) return false;
    FILE *f = fopen(p, "re");
    if (!f) return false;
    *t = (Type){0};
    bool ok = fgets(line, sizeof line, f) && !strncmp(line, "exec", 4) && strchr(line, '\n');
    if (ok) {
        line[strcspn(line, "\n")] = 0;
        snprintf(t->command, sizeof t->command, "%s", line + 4 + strspn(line + 4, " "));
    }
    t->drawn = ok;
    for (int y = 0; y < ICON_H && t->drawn; y++) {
        t->drawn = fgets(line, sizeof line, f) && strcspn(line, "\n") == ICON_W;
        for (int x = 0; x < ICON_W && t->drawn; x++) {
            const char *q = strchr(letters, line[x]);
            if (q && *q) t->dot[y][x] = code[q - letters];
            else t->drawn = false;
        }
    }
    fclose(f);
    return ok;
}

bool type_save(const char *ext, const Type *t)
{
    char p[4096], tmp[4200];
    if (!path_of(p, sizeof p, ext)) return errno = EINVAL, false;
    make_parents(p);
    snprintf(tmp, sizeof tmp, "%s.new.%d", p, (int)getpid());
    FILE *f = fopen(tmp, "we");
    if (!f) return false;
    fprintf(f, "exec %s\n", t->command);
    for (int y = 0; y < ICON_H && t->drawn; y++) {
        for (int x = 0; x < ICON_W; x++)
            for (int i = 0; i < 5; i++)
                if (code[i] == t->dot[y][x]) fputc(letters[i], f);
        fputc('\n', f);
    }
    bool ok = !ferror(f);
    if (fclose(f)) ok = false;
    if (ok && !rename(tmp, p)) return true;
    int e = errno;
    unlink(tmp);
    errno = e;
    return false;
}

bool type_remove(const char *ext)
{
    char p[4096];
    return path_of(p, sizeof p, ext) && !unlink(p);
}

/* 名前の順で、ext の次 (by が 1) か前 (-1) に登録してあるもの。端では反対の端に戻る。なければ false */
bool type_step(const char *ext, int by, char *out)
{
    char dir[4000], name[TYPE_NAME], best[TYPE_NAME] = "", wrap[TYPE_NAME] = "";
    DIR *d = types_dir(dir, sizeof dir) ? opendir(dir) : NULL;
    if (!d) return false;
    for (struct dirent *e; (e = readdir(d));) {
        if (!type_name(name, e->d_name) || strcmp(name, e->d_name)) continue;
        if (strcmp(name, ext) * by > 0 && (!*best || strcmp(name, best) * by < 0)) strcpy(best, name);
        if (!*wrap || strcmp(name, wrap) * by < 0) strcpy(wrap, name);
    }
    closedir(d);
    strcpy(out, *best ? best : wrap);
    return *out;
}
