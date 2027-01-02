/* Wayland 版の試験のために、キーボードとマウスの操作を送る。引数に操作を並べる。
   move X Y / down B / up B / click B / wheel N / key NAME / press NAME / release NAME / sleep MS
   B は left middle right、NAME は linux/input-event-codes.h の KEY_ を除いた名前の一部 */
#define _GNU_SOURCE
#include <linux/input-event-codes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>
#include "virtual-keyboard-unstable-v1-client.h"
#include "wlr-virtual-pointer-unstable-v1-client.h"

static struct wl_seat *seat;
static struct wl_output *output;
static struct zwlr_virtual_pointer_manager_v1 *pm;
static struct zwp_virtual_keyboard_manager_v1 *km;
static struct wl_display *d;
static int W, H;

static void mode(void *u, struct wl_output *o, uint32_t f, int w, int h, int r) { (void)u, (void)o, (void)f, (void)r; W = w, H = h; }
static void geo(void *u, struct wl_output *o, int a, int b, int c, int e, int f, const char *g, const char *h, int i) { (void)u, (void)o, (void)a, (void)b, (void)c, (void)e, (void)f, (void)g, (void)h, (void)i; }
static void done(void *u, struct wl_output *o) { (void)u, (void)o; }
static int S = 1;
static void scale(void *u, struct wl_output *o, int s) { (void)u, (void)o; S = s; }
static const struct wl_output_listener ol = {.geometry = geo, .mode = mode, .done = done, .scale = scale};

static void global(void *u, struct wl_registry *r, uint32_t n, const char *i, uint32_t v)
{
    (void)u, (void)v;
    if (!strcmp(i, "wl_seat")) seat = wl_registry_bind(r, n, &wl_seat_interface, 1);
    if (!strcmp(i, "wl_output") && !output) {
        output = wl_registry_bind(r, n, &wl_output_interface, 2);
        wl_output_add_listener(output, &ol, NULL);
    }
    if (!strcmp(i, "zwlr_virtual_pointer_manager_v1")) pm = wl_registry_bind(r, n, &zwlr_virtual_pointer_manager_v1_interface, 1);
    if (!strcmp(i, "zwp_virtual_keyboard_manager_v1")) km = wl_registry_bind(r, n, &zwp_virtual_keyboard_manager_v1_interface, 1);
}
static void gone(void *u, struct wl_registry *r, uint32_t n) { (void)u, (void)r, (void)n; }
static const struct wl_registry_listener rl = {global, gone};

static uint32_t now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void rest(int ms) { wl_display_roundtrip(d); usleep(ms * 1000); }

static struct xkb_state *st;
static int code(const char *s)
{
    static const struct { const char *n; int c; } k[] = {
        {"alt", KEY_LEFTALT}, {"ctrl", KEY_LEFTCTRL}, {"shift", KEY_LEFTSHIFT}, {"super", KEY_LEFTMETA}, {"tab", KEY_TAB},
        {"esc", KEY_ESC}, {"enter", KEY_ENTER}, {"space", KEY_SPACE}, {"left", KEY_LEFT}, {"right", KEY_RIGHT}, {"up", KEY_UP},
        {"down", KEY_DOWN}, {"backspace", KEY_BACKSPACE}, {"slash", KEY_SLASH}, {"dot", KEY_DOT}, {"minus", KEY_MINUS},
        {"power", KEY_POWER}};
    for (size_t i = 0; i < sizeof k / sizeof *k; i++) if (!strcmp(k[i].n, s)) return k[i].c;
    if (*s == 'F' && s[1]) { const int n = atoi(s + 1); return n <= 10 ? KEY_F1 + n - 1 : KEY_F11 + n - 11; }
    struct xkb_keymap *m = xkb_state_get_keymap(st);
    for (int c = 8; c < 100; c++) if (xkb_state_key_get_utf32(st, c) == (uint32_t)*s) return c - 8;
    (void)m;
    fprintf(stderr, "key %s?\n", s);
    exit(1);
}

int main(int c, char **v)
{
    d = wl_display_connect(NULL);
    if (!d) return 1;
    wl_registry_add_listener(wl_display_get_registry(d), &rl, NULL);
    wl_display_roundtrip(d);
    wl_display_roundtrip(d);
    struct zwlr_virtual_pointer_v1 *p = zwlr_virtual_pointer_manager_v1_create_virtual_pointer(pm, seat);
    struct zwp_virtual_keyboard_v1 *k = zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(km, seat);
    struct xkb_context *x = xkb_context_new(0);
    struct xkb_keymap *m = xkb_keymap_new_from_names(x, NULL, 0);
    st = xkb_state_new(m);
    struct xkb_state *live = xkb_state_new(m);
    char *s = xkb_keymap_get_as_string(m, XKB_KEYMAP_FORMAT_TEXT_V1);
    const int fd = memfd_create("keymap", 0);
    if (write(fd, s, strlen(s) + 1) < 0) return 1;
    zwp_virtual_keyboard_v1_keymap(k, 1, fd, strlen(s) + 1);
    rest(50);
    for (int i = 1; i < c; i++) {
        const char *o = v[i];
#define NEXT (i + 1 < c ? v[++i] : "")
        if (!strcmp(o, "move")) {
            const int mx = atoi(NEXT), my = atoi(NEXT);
            zwlr_virtual_pointer_v1_motion_absolute(p, now(), mx * 2 + 1, my * 2 + 1, W / S * 2, H / S * 2);
            zwlr_virtual_pointer_v1_frame(p);
        } else if (!strcmp(o, "down") || !strcmp(o, "up") || !strcmp(o, "click")) {
            const char *b = NEXT;
            const int n = *b == 'l' ? BTN_LEFT : *b == 'r' ? BTN_RIGHT : BTN_MIDDLE;
            if (*o != 'u') zwlr_virtual_pointer_v1_button(p, now(), n, 1), zwlr_virtual_pointer_v1_frame(p), rest(30);
            if (*o != 'd') zwlr_virtual_pointer_v1_button(p, now(), n, 0), zwlr_virtual_pointer_v1_frame(p);
        } else if (!strcmp(o, "wheel")) {
            const int n = atoi(NEXT);
            zwlr_virtual_pointer_v1_axis_source(p, 0);
            zwlr_virtual_pointer_v1_axis_discrete(p, now(), 0, wl_fixed_from_int(n * 15), n);
            zwlr_virtual_pointer_v1_frame(p);
        } else if (!strcmp(o, "sleep")) {
            rest(atoi(NEXT));
        } else if (!strcmp(o, "key") || !strcmp(o, "press") || !strcmp(o, "release")) {
            const int n = code(NEXT);
            for (int dn = *o != 'r'; dn >= (*o == 'p'); dn--) {
                zwp_virtual_keyboard_v1_key(k, now(), n, dn);
                xkb_state_update_key(live, n + 8, dn ? XKB_KEY_DOWN : XKB_KEY_UP);
                zwp_virtual_keyboard_v1_modifiers(k, xkb_state_serialize_mods(live, XKB_STATE_MODS_DEPRESSED), 0,
                                                  xkb_state_serialize_mods(live, XKB_STATE_MODS_LOCKED), 0);
                rest(20);
            }
        } else {
            fprintf(stderr, "%s?\n", o);
            return 1;
        }
        rest(30);
    }
    rest(100);
    wl_display_disconnect(d);
    return 0;
}
