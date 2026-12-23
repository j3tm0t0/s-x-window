/* メモリ情報 */
#include "sxw.h"
#include <X11/keysym.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define MW 224
#define MH 89

/* /proc/meminfo の項目を K バイトで返す。なければ -1 */
static long long item(const char *name)
{
    FILE *f = fopen("/proc/meminfo", "re");
    char line[256];
    long long v = -1;
    size_t n = strlen(name);
    while (f && v < 0 && fgets(line, sizeof line, f))
        if (!strncmp(line, name, n) && line[n] == ':') sscanf(line + n + 1, "%lld", &v);
    if (f) fclose(f);
    return v;
}

/* 続いている空きのうち、最も大きいもの。/proc/buddyinfo は、2 の累乗のページ数ごとの空きの数を並べている */
static long long largest(void)
{
    FILE *f = fopen("/proc/buddyinfo", "re");
    char line[512];
    int best = -1;
    while (f && fgets(line, sizeof line, f)) {
        char *p = strstr(line, "zone");
        int skip = 0;
        if (!p) continue;
        sscanf(p, "zone %*s%n", &skip);
        p += skip;
        long n;
        int len;
        for (int order = 0; sscanf(p, "%ld%n", &n, &len) == 1; order++, p += len)
            if (n > 0 && order > best) best = order;
    }
    if (f) fclose(f);
    return best < 0 ? -1 : (sysconf(_SC_PAGESIZE) / 1024LL) << best;
}

/* 3 桁ごとに区切る */
static void commas(char *s, size_t n, long long v)
{
    char d[32];
    if (v < 0) {
        snprintf(s, n, "-");
        return;
    }
    int len = snprintf(d, sizeof d, "%lld", v);
    size_t j = 0;
    for (int i = 0; i < len && j + 2 < n; i++) {
        if (i && (len - i) % 3 == 0) s[j++] = ',';
        s[j++] = d[i];
    }
    s[j] = 0;
}

static void draw(Window w, const long long *v)
{
    static const char *const name[] = {"主記憶容量", "あき容量", "連続あきブロック"};
    Canvas c = canvas_new(MW, MH, L);
    fill(&c, 2, 0, MW - 1, 0, D);
    for (int i = 0; i < 3; i++) {
        char s[40];
        app_text(&c, 22, 16 + 20 * i, name[i]);
        commas(s, sizeof s, v[i]);
        app_text(&c, 164 - text_width(s), 16 + 20 * i, s);
        app_text(&c, 170, 16 + 20 * i, "Kバイト");
    }
    blit(&c, w, 0, 0, 0);
    canvas_free(&c);
}

static long long now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

int meminfo_main(void)
{
    Window w = app_window("meminfo", "メモリ情報", MW, MH, APP_NORMAL);
    XMapWindow(dpy, w);
    long long v[3] = {0}, old[3] = {0};
    long long next = 0;  /* 次に値を調べる時刻 */
    for (;;) {
        XEvent e;
        bool redraw = false;
        long long rest = next - now();
        if (app_event(&e, rest > 0 ? rest : 0)) {
            if (app_closed(&e) || (e.type == KeyPress && XLookupKeysym(&e.xkey, 0) == XK_Escape)) break;
            if (e.type == Expose && !e.xexpose.count) redraw = true;
            else if (now() < next) continue;
        }
        next = now() + 2000;
        v[0] = item("MemTotal");
        v[1] = item("MemAvailable");
        v[2] = largest();
        if (redraw || memcmp(v, old, sizeof v)) draw(w, v);
        memcpy(old, v, sizeof v);
    }
    XCloseDisplay(dpy);
    return 0;
}
