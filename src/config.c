/* 設定ファイル。1 行に 1 つ、「名前 値」の形で書く。書き方は README.md にある */
#include "sxw.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DEFAULTS {.announce = true, .beside = true, .snap = true}
Config conf = DEFAULTS;

#ifdef SXW_WAYLAND
void config_reset(void)
{
    menu_clear(&conf.apps);
    menu_clear(&conf.desktop);
    menu_clear(&conf.startup);
    conf = (Config)DEFAULTS;
    keys_reset();
    draw_reset();
}
#endif

static const char *file;
static int line;
static bool unclosed;   /* この行に、閉じる引用符のない語があった */

static void bad(const char *why, const char *what)
{
    fprintf(stderr, "s-x-window: %s:%d: %s: %s\n", file, line, why, what);
}

/* 次の語を切り出す。"" で囲めば空白を含められる。なければ空の文字列 */
static char *word(char **p)
{
    char *s = *p + strspn(*p, " \t"), *e;
    if (*s == '"') {
        s++;
        e = s + strcspn(s, "\"");
        if (!*e && !unclosed) {
            bad("閉じる引用符がない", s);
            unclosed = true;
        }
    } else {
        e = s + strcspn(s, " \t");
    }
    *p = e + (*e != 0);
    *e = 0;
    *p += strspn(*p, " \t");
    return s;
}

static bool yes(const char *v, bool *out)
{
    if (!strcmp(v, "yes")) *out = true;
    else if (!strcmp(v, "no")) *out = false;
    else return false;
    return true;
}

static void set_color(const char *name, const char *v)
{
    static const char *const names[NCOLORS] = {[K] = "black", [D] = "dark", [L] = "light", [W] = "white", [G] = "green"};
    unsigned int r, g, b;
    char end;
    if (sscanf(v, "#%2x%2x%2x%c", &r, &g, &b, &end) != 3 || strlen(v) != 7 || strspn(v + 1, "0123456789abcdefABCDEF") != 6) {
        bad("色は #RRGGBB で書く", v);
        return;
    }
    for (int i = 0; i < NCOLORS; i++)
        if (!strcmp(name, names[i])) {
            draw_color(i, r, g, b);
            return;
        }
    bad("色の名前が違う", name);
}

static void set_menu(char *p)
{
    char *which = word(&p), *label = word(&p);
    Menu *m = !strcmp(which, "apps") ? &conf.apps : !strcmp(which, "desktop") ? &conf.desktop : NULL;
    if (unclosed) return;
    if (!m) bad("メニューの名前が違う", which);
    else if (!strcmp(label, "-") && !*p) menu_add(m, "", ACT_SEPARATOR, NULL);
    else if (!*label || !*p) bad("項目名とコマンドが要る", label);
    else menu_add(m, label, ACT_EXEC, p);
}

/* 値の後に余分な語があれば、理由を出して真を返す。引用符が閉じていないときも真 */
static bool extra(const char *rest)
{
    if (unclosed) return true;
    if (*rest) bad("余分な語がある", rest);
    return *rest;
}

static void parse(char *p)
{
    unclosed = false;
    char *key = word(&p);
    if (unclosed) return;
    if (!strcmp(key, "menu")) {
        set_menu(p);
    } else if (!strcmp(key, "startup")) {
        if (*p) menu_add(&conf.startup, "", ACT_EXEC, p);
        else bad("コマンドが要る", key);
    } else if (!strcmp(key, "bind")) {
        char *k = word(&p), *act = word(&p);
        if (unclosed || (strcmp(act, "exec") && extra(p))) return;
        const char *why = keys_bind(k, act, p);
        if (why) bad(why, *act ? act : k);
    } else if (!strcmp(key, "color")) {
        char *name = word(&p), *v = word(&p);
        if (!extra(p)) set_color(name, v);
    } else if (!strcmp(key, "font")) {
        char *path = word(&p), full[4096];
        const char *home = getenv("HOME");
        if (extra(p)) return;
        if (!strncmp(path, "~/", 2) && home) {
            snprintf(full, sizeof full, "%s%s", home, path + 1);
            path = full;
        }
        const char *why = font_load(path);
        if (why) bad(why, path);
    } else if (!strcmp(key, "scale")) {
        char *v = word(&p);
        if (extra(p)) return;
        if (!strcmp(v, "auto")) conf.scale = 0;
        else if (v[0] >= '1' && v[0] <= '8' && !v[1]) conf.scale = v[0] - '0';
        else bad("倍率は auto か 1 から 8 で書く", v);
    } else if (!strcmp(key, "app-scale")) {  /* Wayland 版だけが使う */
        char *v = word(&p);
        if (extra(p)) return;
        if (!strcmp(v, "same")) conf.app_scale = 0;
        else if (v[0] >= '1' && v[0] <= '8' && !v[1]) conf.app_scale = v[0] - '0';
        else bad("アプリの倍率は same か 1 から 8 で書く", v);
    } else if (!strcmp(key, "announce-scale")) {
        char *v = word(&p);
        if (!extra(p) && !yes(v, &conf.announce)) bad("yes か no で書く", v);
    } else if (!strcmp(key, "maximize-beside-icons")) {
        char *v = word(&p);
        if (!extra(p) && !yes(v, &conf.beside)) bad("yes か no で書く", v);
    } else if (!strcmp(key, "snap-to-edges")) {
        char *v = word(&p);
        if (!extra(p) && !yes(v, &conf.snap)) bad("yes か no で書く", v);
    } else {
        bad("設定の名前が違う", key);
    }
}

/* path が NULL なら、$XDG_CONFIG_HOME か ~/.config の下を読む。なければ既定のまま */
void config_load(const char *path)
{
    char def[4096];
    bool named = path;
    if (!path) {
        const char *x = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
        if (x && *x == '/') snprintf(def, sizeof def, "%s/s-x-window/config", x);
        else if (home) snprintf(def, sizeof def, "%s/.config/s-x-window/config", home);
        else return;
        path = def;
    }
    FILE *f = fopen(path, "re");
    if (!f) {
        if (named || errno != ENOENT) fprintf(stderr, "s-x-window: %s: %s\n", path, strerror(errno));
        return;
    }
    char *s = NULL;
    size_t cap = 0;
    ssize_t n;
    file = path;
    line = 0;
    while ((n = getline(&s, &cap, f)) >= 0) {
        line++;
        while (n > 0 && strchr("\r\n \t", s[n - 1])) s[--n] = 0;
        char *p = s + strspn(s, " \t");
        if (*p && *p != '#') parse(p);
    }
    free(s);
    fclose(f);
}
