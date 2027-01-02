/* コンポジタの本体。画面、アプリのウィンドウ、パネル (layer-shell)、画面のロックなど */
#include "wl.h"
#include <X11/Xatom.h>
#include <errno.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wlr/backend/multi.h>
#include <wlr/backend/session.h>
#include <wlr/render/allocator.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_data_control_v1.h>
#include <wlr/types/wlr_data_device.h>
#include <wlr/types/wlr_ext_data_control_v1.h>
#include <wlr/types/wlr_ext_image_capture_source_v1.h>
#include <wlr/types/wlr_ext_image_copy_capture_v1.h>
#include <wlr/types/wlr_fractional_scale_v1.h>
#include <wlr/types/wlr_layer_shell_v1.h>
#include <wlr/types/wlr_output_management_v1.h>
#include <wlr/types/wlr_output_power_management_v1.h>
#include <wlr/types/wlr_presentation_time.h>
#include <wlr/types/wlr_primary_selection.h>
#include <wlr/types/wlr_primary_selection_v1.h>
#include <wlr/types/wlr_screencopy_v1.h>
#include <wlr/types/wlr_server_decoration.h>
#include <wlr/types/wlr_session_lock_v1.h>
#include <wlr/types/wlr_single_pixel_buffer_v1.h>
#include <wlr/types/wlr_subcompositor.h>
#include <wlr/types/wlr_viewporter.h>
#include <wlr/types/wlr_xdg_activation_v1.h>
#include <wlr/types/wlr_xdg_decoration_v1.h>
#include <wlr/types/wlr_xdg_output_v1.h>
#include <wlr/util/log.h>

Server sv;

static struct wlr_backend *backend;
static struct wlr_renderer *renderer;
static struct wlr_allocator *allocator;
static struct wlr_compositor *compositor;
static struct wlr_scene_output_layout *scene_layout;
static struct wlr_xdg_shell *xdg_shell;
static struct wlr_layer_shell_v1 *layer_shell;
static struct wlr_output_manager_v1 *output_manager;
static struct wlr_server_decoration_manager *kde_decorations;
static int fixed_scale;  /* 設定で決めた倍率。0 なら画面ごとに決める */

static struct wl_listener new_output, layout_change, new_toplevel, new_popup, new_decoration, new_layer, new_x11, x11_ready,
    set_selection, set_primary, request_drag, start_drag, output_apply, output_test, output_power, new_lock, activation;

static Monitor *known;   /* 前に知らせた画面の並び */
static int nknown;
static void arrange_layers(Output *s);
static void refresh_wallpaper(void);

/* ---- 画面 ---- */

static Output *screen_of(const struct wlr_output *o)
{
    Output *s;
    wl_list_for_each(s, &sv.screens, link) if (s->out == o) return s;
    return NULL;
}

int sv_monitors(Monitor **m)
{
    *m = calloc(wl_list_length(&sv.screens) + 1, sizeof **m);
    if (!*m) exit(1);
    int n = 0;
    struct wlr_output_layout_output *o;
    wl_list_for_each(o, &sv.layout->outputs, link) {
        struct wlr_box b;
        wlr_output_layout_get_box(sv.layout, o->output, &b);
        if (b.width < 1 || b.height < 1 || n >= wl_list_length(&sv.screens)) continue;
        snprintf((*m)[n].name, sizeof (*m)[n].name, "%s", o->output->name);
        (*m)[n].r = (Rect){b.x, b.y, b.width, b.height};
        (*m)[n].mm_w = o->output->phys_width;
        (*m)[n++].mm_h = o->output->phys_height;
    }
    return n;
}

/* X 版と同じく、画面の ppi から整数の倍率を決める */
static float scale_for(const struct wlr_output *o, int width)
{
    if (fixed_scale) return fixed_scale;
    const double ppi = o->phys_width > 0 ? width * 25.4 / o->phys_width : 0;
    int s = ppi >= 50 && ppi <= 800 ? (int)(ppi / 110 + 0.5) : 1;
    while (s > 1 && width / s < 640) s--;
    return s < 1 ? 1 : s;
}

/* ふつうは、全体をコンポジタが拡大し、枠などは 1 倍で描く。アプリの倍率が別に決めてあれば、コンポジタはその分だけ拡大し、
   枠などは、残りの分を X 版と同じように自分で拡大して描く */
int wayland_scale(int want, int app)
{
    Output *s;
    int draw = 1;
    fixed_scale = want;
    if (app) {
        int all = want ? want : app;
        wl_list_for_each(s, &sv.screens, link)
            if (!want && s->out->width > 0) {
                all = (int)scale_for(s->out, s->out->width);
                break;
            }
        draw = all > app ? (all + app / 2) / app : 1;
        fixed_scale = app;
    }
    wl_list_for_each(s, &sv.screens, link) {
        const float f = scale_for(s->out, s->out->width);
        if (s->out->width < 1 || s->out->scale == f) continue;
        struct wlr_output_state st;
        wlr_output_state_init(&st);
        wlr_output_state_set_scale(&st, f);
        wlr_output_commit_state(s->out, &st);
        wlr_output_state_finish(&st);
    }
    x_set_root_size();
    return draw;
}

static void on_frame(struct wl_listener *l, void *data)
{
    (void)data;
    Output *s = wl_container_of(l, s, frame);
    wlr_scene_output_commit(s->scene, NULL);
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    wlr_scene_output_send_frame_done(s->scene, &now);
}

static void on_output_state(struct wl_listener *l, void *data)
{
    Output *s = wl_container_of(l, s, state);
    const struct wlr_output_event_request_state *e = data;
    wlr_output_commit_state(s->out, e->state);
}

static void on_output_destroy(struct wl_listener *l, void *data)
{
    (void)data;
    Output *s = wl_container_of(l, s, destroy);
    wl_list_remove(&s->frame.link);
    wl_list_remove(&s->state.link);
    wl_list_remove(&s->destroy.link);
    wl_list_remove(&s->link);
    free(s);
}

static void add_to_layout(Output *s, bool automatic, int x, int y)
{
    struct wlr_output_layout_output *lo =
        automatic ? wlr_output_layout_add_auto(sv.layout, s->out) : wlr_output_layout_add(sv.layout, s->out, x, y);
    if (lo) wlr_scene_output_layout_add_output(scene_layout, lo, s->scene);
}

static void on_new_output(struct wl_listener *l, void *data)
{
    (void)l;
    struct wlr_output *o = data;
    if (o->non_desktop || !wlr_output_init_render(o, allocator, renderer)) return;
    struct wlr_output_state st;
    wlr_output_state_init(&st);
    wlr_output_state_set_enabled(&st, true);
    const struct wlr_output_mode *mode = wlr_output_preferred_mode(o);
    if (mode) wlr_output_state_set_mode(&st, (struct wlr_output_mode *)mode);
    wlr_output_state_set_scale(&st, scale_for(o, mode ? mode->width : o->width));
    const bool ok = wlr_output_commit_state(o, &st);
    wlr_output_state_finish(&st);
    if (!ok) fprintf(stderr, "s-x-window: 画面 %s を使えない\n", o->name);
    Output *s = calloc(1, sizeof *s);
    if (!s) return;
    s->out = o;
    o->data = s;
    s->scene = wlr_scene_output_create(sv.scene, o);
    LISTEN(&o->events.frame, &s->frame, on_frame);
    LISTEN(&o->events.request_state, &s->state, on_output_state);
    LISTEN(&o->events.destroy, &s->destroy, on_output_destroy);
    wl_list_insert(sv.screens.prev, &s->link);
    if (ok) add_to_layout(s, true, 0, 0);
}

static void tell_output_manager(void)
{
    struct wlr_output_configuration_v1 *c = wlr_output_configuration_v1_create();
    Output *s;
    wl_list_for_each(s, &sv.screens, link) {
        struct wlr_output_configuration_head_v1 *h = wlr_output_configuration_head_v1_create(c, s->out);
        struct wlr_box b;
        wlr_output_layout_get_box(sv.layout, s->out, &b);
        h->state.x = b.x, h->state.y = b.y;
    }
    wlr_output_manager_v1_set_configuration(output_manager, c);
}

static void on_layout_change(struct wl_listener *l, void *data)
{
    (void)l, (void)data;
    Output *s;
    wl_list_for_each(s, &sv.screens, link) arrange_layers(s);
    Monitor *m;
    const int n = sv_monitors(&m);
    if (n && (n != nknown || memcmp(m, known, n * sizeof *m))) {
        free(known);
        known = m;
        nknown = n;
        refresh_wallpaper();
        if (dpy) x_screens_changed();
    } else {
        free(m);
    }
    tell_output_manager();
    sv.dirty = true;
}

/* wlr-randr などからの、画面の設定 */
static void configure_outputs(struct wlr_output_configuration_v1 *c, bool test)
{
    bool ok = true;
    struct wlr_output_configuration_head_v1 *h;
    wl_list_for_each(h, &c->heads, link) {
        Output *s = screen_of(h->state.output);
        struct wlr_output_state st;
        wlr_output_state_init(&st);
        wlr_output_head_v1_state_apply(&h->state, &st);
        if (!s || !(test ? wlr_output_test_state(s->out, &st) : wlr_output_commit_state(s->out, &st))) ok = false;
        else if (!test && h->state.enabled) add_to_layout(s, false, h->state.x, h->state.y);
        else if (!test) wlr_output_layout_remove(sv.layout, s->out);
        wlr_output_state_finish(&st);
    }
    if (ok) wlr_output_configuration_v1_send_succeeded(c);
    else wlr_output_configuration_v1_send_failed(c);
    wlr_output_configuration_v1_destroy(c);
    if (!test) tell_output_manager();
}

static void on_output_apply(struct wl_listener *l, void *data) { (void)l; configure_outputs(data, false); }
static void on_output_test(struct wl_listener *l, void *data) { (void)l; configure_outputs(data, true); }

/* スリープの代わりに、画面をロックして消す。キーやマウスを操作すると点ける */
static bool blanked;
static Time blanked_at;

static void power_output(struct wlr_output *o, bool on)
{
    struct wlr_output_state st;
    wlr_output_state_init(&st);
    wlr_output_state_set_enabled(&st, on);
    if (!wlr_output_commit_state(o, &st)) fprintf(stderr, "s-x-window: 画面 %s を%s\n", o->name, on ? "点けられない" : "消せない");
    wlr_output_state_finish(&st);
}

void wayland_blank(void)
{
    /* ロックのプログラムが落ちてロックだけが残っているときも、起動し直せば解除できる */
    if (!sv_lock_surface()) spawn("exec swaylock");
    Output *s;
    wl_list_for_each(s, &sv.screens, link) {
        if (!s->out->enabled) continue;
        power_output(s->out, false);
        s->off = !s->out->enabled;
        if (s->off) blanked = true;
    }
    blanked_at = x_now();
}

bool sv_wake(bool moved)
{
    /* ボタンを押した手が触れて動いただけで、すぐに点かないようにする */
    if (!blanked || (moved && x_now() - blanked_at < 1000)) return false;
    blanked = false;
    Output *s;
    wl_list_for_each(s, &sv.screens, link) {
        if (s->off && !s->out->enabled) power_output(s->out, true);
        s->off = false;
    }
    return true;
}

/* 画面を消すなど。並びは変えない */
static void on_output_power(struct wl_listener *l, void *data)
{
    (void)l;
    const struct wlr_output_power_v1_set_mode_event *e = data;
    const bool on = e->mode == ZWLR_OUTPUT_POWER_V1_MODE_ON;
    if (on) sv_wake(false);
    if (e->output->enabled != on) power_output(e->output, on);
}

/* ---- 背景と矢印 ---- */

static struct { uint32_t *p; int w, h; } tile;
static struct wlr_scene_buffer *wall;

static void refresh_wallpaper(void)
{
    if (!tile.p || !nknown) return;
    int x0 = known[0].r.x, y0 = known[0].r.y, x1 = x0, y1 = y0;
    for (int i = 0; i < nknown; i++) {
        const Rect r = known[i].r;
        if (r.x < x0) x0 = r.x;
        if (r.y < y0) y0 = r.y;
        if (r.x + r.w > x1) x1 = r.x + r.w;
        if (r.y + r.h > y1) y1 = r.y + r.h;
    }
    if (x1 - x0 > 16384 || y1 - y0 > 16384) return;
    Pixels *p = pixels_new(x1 - x0, y1 - y0, false);
    for (int y = 0; y < y1 - y0; y++)
        for (int x = 0; x < x1 - x0; x++) p->data[(size_t)y * (x1 - x0) + x] = tile.p[y % tile.h * tile.w + x % tile.w];
    if (!wall) wall = wlr_scene_buffer_create(sv.wall, NULL);
    wlr_scene_buffer_set_filter_mode(wall, WLR_SCALE_FILTER_NEAREST);
    wlr_scene_buffer_set_buffer(wall, &p->base);
    wlr_scene_node_set_position(&wall->node, x0, y0);
    wlr_buffer_drop(&p->base);
}

void sv_wallpaper(const uint32_t *p, int w, int h)
{
    free(tile.p);
    tile.p = malloc((size_t)w * h * 4);
    if (!tile.p) return;
    memcpy(tile.p, p, (size_t)w * h * 4);
    tile.w = w;
    tile.h = h;
    refresh_wallpaper();
}

static Pixels *arrow;       /* 1 倍の絵 */
static Pixels *big_arrow;   /* 画面の倍率に合わせたもの */
static int arrow_scale;

static void tell_x11_arrow(void)
{
    if (arrow && sv.xwayland && sv.xwayland->xwm)
        wlr_xwayland_set_cursor(sv.xwayland, (uint8_t *)arrow->data, arrow->base.width * 4, arrow->base.width, arrow->base.height, 0, 0);
}

void sv_arrow(Pixels *p)
{
    if (arrow) wlr_buffer_drop(&arrow->base);
    arrow = p;
    arrow_scale = 0;
    tell_x11_arrow();
    sv_show_arrow();
}

void sv_show_arrow(void)
{
    if (!arrow) return;
    int s = 1;
    const Output *o;
    wl_list_for_each(o, &sv.screens, link) if (o->out->scale > s) s = (int)ceilf(o->out->scale);
    if (s != arrow_scale) {
        const int w = arrow->base.width, h = arrow->base.height;
        Pixels *b = pixels_new(w * s, h * s, true);
        for (int y = 0; y < h * s; y++)
            for (int x = 0; x < w * s; x++) b->data[y * w * s + x] = arrow->data[y / s * w + x / s];
        if (big_arrow) wlr_buffer_drop(&big_arrow->base);
        big_arrow = b;
        arrow_scale = s;
    }
    wlr_cursor_set_buffer(sv.cursor, &big_arrow->base, 0, 0, arrow_scale);
}

/* ---- アプリのウィンドウ ---- */

static struct wlr_surface *surface_of(const View *v)
{
    return v->xdg ? v->xdg->base->surface : v->x11->surface;
}

static View *view_by_id(Window id)
{
    const XWin *w = x_find(id);
    return w ? w->view : NULL;
}

static void set_text(Window id, const char *s)
{
    XChangeProperty(dpy, id, _NET_WM_NAME, UTF8_STRING, 8, PropModeReplace, (const unsigned char *)(s ? s : ""), s ? strlen(s) : 0);
}

static void set_atoms(Window id, Atom prop, const Atom *a, int n)
{
    long v[16];
    for (int i = 0; i < n && i < 16; i++) v[i] = a[i];
    XChangeProperty(dpy, id, prop, XA_ATOM, 32, PropModeReplace, (const unsigned char *)v, n < 16 ? n : 16);
}

static char *copy(const char *s) { return s ? strdup(s) : NULL; }

static void read_class(View *v)
{
    XWin *w = x_find(v->id);
    if (!w) return;
    free(w->name);
    free(w->class);
    w->name = copy(v->xdg ? v->xdg->app_id : v->x11->instance);
    w->class = copy(v->xdg ? v->xdg->app_id : v->x11->class);
}

static void read_title(View *v)
{
    if (v->id) set_text(v->id, v->xdg ? v->xdg->title : v->x11->title);
}

/* 枠を自分で描くアプリか */
static bool wants_bare(const View *v)
{
    if (v->x11) return v->x11->decorations & (WLR_XWAYLAND_SURFACE_DECORATIONS_NO_TITLE | WLR_XWAYLAND_SURFACE_DECORATIONS_NO_BORDER);
    const struct wlr_xdg_toplevel_decoration_v1 *d = v->xdg->base->data;
    if (d) return d->requested_mode == WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE;
    const struct wlr_server_decoration *k;  /* GTK 3 など */
    wl_list_for_each(k, &kde_decorations->decorations, link)
        if (k->surface == v->xdg->base->surface) return k->mode != WLR_SERVER_DECORATION_MANAGER_MODE_SERVER;
    return true;
}

static void read_bare(View *v)
{
    const bool bare = wants_bare(v);
    if (!v->id) {
        v->bare = bare;
        return;
    }
    const long have = bare != v->bare;
    v->bare = bare;
    if (!have) return;
    const long hints[5] = {2, 0, !bare, 0, 0};
    XChangeProperty(dpy, v->id, _MOTIF_WM_HINTS, _MOTIF_WM_HINTS, 32, PropModeReplace, (const unsigned char *)hints, 5);
}

static void read_hints(View *v, bool tell)
{
    XWin *w = x_find(v->id);
    if (!w) return;
    XSizeHints h = {0};
    if (v->xdg) {
        const struct wlr_xdg_toplevel_state *s = &v->xdg->current;
        h.min_width = s->min_width, h.min_height = s->min_height, h.max_width = s->max_width, h.max_height = s->max_height;
        if (h.min_width || h.min_height) h.flags |= PMinSize;
        if (h.max_width || h.max_height) h.flags |= PMaxSize;
    } else if (v->x11->size_hints) {
        const xcb_size_hints_t *s = v->x11->size_hints;
        h.flags = s->flags & (USPosition | PPosition | PMinSize | PMaxSize | PResizeInc | PAspect | PBaseSize | PWinGravity);
        h.min_width = s->min_width, h.min_height = s->min_height, h.max_width = s->max_width, h.max_height = s->max_height;
        h.width_inc = s->width_inc, h.height_inc = s->height_inc;
        h.base_width = s->base_width, h.base_height = s->base_height;
        h.min_aspect.x = s->min_aspect_num, h.min_aspect.y = s->min_aspect_den;
        h.max_aspect.x = s->max_aspect_num, h.max_aspect.y = s->max_aspect_den;
        h.win_gravity = s->win_gravity;
    }
    if (!memcmp(&h, &w->hints, sizeof h)) return;
    w->hints = h;
    if (tell) x_prop_changed(v->id, XA_WM_NORMAL_HINTS);
}

static View *view_of_xdg(const struct wlr_xdg_toplevel *t)
{
    View *v;
    wl_list_for_each(v, &sv.views, link) if (v->xdg == t) return v;
    return NULL;
}

static View *view_of_x11(const struct wlr_xwayland_surface *x)
{
    View *v;
    wl_list_for_each(v, &sv.views, link) if (v->x11 == x) return v;
    return NULL;
}

static void read_parent(View *v, bool tell)
{
    XWin *w = x_find(v->id);
    if (!w) return;
    const View *p = v->xdg ? v->xdg->parent ? view_of_xdg(v->xdg->parent) : NULL
                           : v->x11->parent ? view_of_x11(v->x11->parent) : NULL;
    const Window t = p ? p->id : None;
    if (t == w->transient) return;
    w->transient = t;
    if (tell) x_prop_changed(v->id, XA_WM_TRANSIENT_FOR);
}

static void read_x11_type(View *v)
{
    const Atom none[1] = {None};
    Atom a = None;
#define IS(t) wlr_xwayland_surface_has_window_type(v->x11, WLR_XWAYLAND_NET_WM_WINDOW_TYPE_##t)
    if (IS(DIALOG)) a = _NET_WM_WINDOW_TYPE_DIALOG;
    else if (IS(DOCK)) a = _NET_WM_WINDOW_TYPE_DOCK;
    else if (IS(DESKTOP)) a = _NET_WM_WINDOW_TYPE_DESKTOP;
    else if (IS(SPLASH)) a = _NET_WM_WINDOW_TYPE_SPLASH;
    else if (IS(NOTIFICATION)) a = _NET_WM_WINDOW_TYPE_NOTIFICATION;
#undef IS
    set_atoms(v->id, _NET_WM_WINDOW_TYPE, a ? &a : none, a != None);
}

static void read_x11_strut(View *v)
{
    const xcb_ewmh_wm_strut_partial_t *s = v->x11->strut_partial;
    if (!s) return;
    const long p[12] = {s->left, s->right, s->top, s->bottom, s->left_start_y, s->left_end_y, s->right_start_y, s->right_end_y,
                        s->top_start_x, s->top_end_x, s->bottom_start_x, s->bottom_end_x};
    XChangeProperty(dpy, v->id, _NET_WM_STRUT_PARTIAL, XA_CARDINAL, 32, PropModeReplace, (const unsigned char *)p, 12);
}

/* 開く前に求められた状態 */
static void read_state(View *v)
{
    Atom a[8];
    int n = 0;
    const bool max = v->xdg ? v->xdg->requested.maximized : v->x11->maximized_vert && v->x11->maximized_horz;
    if (max) a[n++] = _NET_WM_STATE_MAXIMIZED_VERT, a[n++] = _NET_WM_STATE_MAXIMIZED_HORZ;
    if (v->xdg ? v->xdg->requested.fullscreen : v->x11->fullscreen) a[n++] = _NET_WM_STATE_FULLSCREEN;
    if (v->x11 && v->x11->modal) a[n++] = _NET_WM_STATE_MODAL;
    set_atoms(v->id, _NET_WM_STATE, a, n);
}

/* ウィンドウマネージャに開かせる */
static void open_view(View *v, int x, int y, int w, int h)
{
    v->w = v->seen_w = w;
    v->h = v->seen_h = h;
    v->sent = v->force = v->activated = v->full = false;
    x_open(v, x, y, w, h);
    XWin *n = x_find(v->id);
    n->covered = true;
    if (v->xdg) {
        struct wl_client *c = wl_resource_get_client(v->xdg->resource);
        wl_client_get_credentials(c, &n->pid, NULL, NULL);
        n->owner = (uintptr_t)c;
    } else {
        n->pid = v->x11->pid;
        n->owner = v->x11->window_id & ~0x1fffffu;  /* 接続ごとの番号。Xwayland では、下の 21 ビットが接続の中の番号 */
        n->input = wlr_xwayland_surface_icccm_input_model(v->x11) != WLR_ICCCM_INPUT_MODEL_NONE;
        read_x11_type(v);
        read_x11_strut(v);
    }
    v->bare = false;
    read_bare(v);
    read_class(v);
    read_title(v);
    read_hints(v, false);
    read_parent(v, false);
    read_state(v);
    x_request_map(v);
}

static void nearest(struct wlr_scene_buffer *b, int x, int y, void *data)
{
    (void)x, (void)y, (void)data;
    wlr_scene_buffer_set_filter_mode(b, WLR_SCALE_FILTER_NEAREST);
}

/* 位置と大きさを、変わった分だけアプリに伝える */
static void sync_view(View *v)
{
    const XWin *w = v->id ? x_find(v->id) : NULL;
    if (!w) return;
    x_origin(w, &v->x, &v->y);
    const bool resized = v->w != w->w || v->h != w->h;
    v->w = w->w;
    v->h = w->h;
    if (v->xdg) {
        if ((!v->sent && (v->w != v->seen_w || v->h != v->seen_h)) || (v->sent && (v->sent_w != v->w || v->sent_h != v->h)) ||
            (!v->sent && resized)) {
            wlr_xdg_toplevel_set_size(v->xdg, v->w, v->h);
            v->sent = true;
            v->sent_w = v->w;
            v->sent_h = v->h;
        }
        if (!v->sent && v->xdg->scheduled.width != v->w) {  /* アプリが決めた大きさも、次の知らせで変わらないように覚えさせる */
            wlr_xdg_toplevel_set_size(v->xdg, v->w, v->h);
            v->sent = true;
            v->sent_w = v->w;
            v->sent_h = v->h;
        }
        /* 大きさを変えた後、アプリが描き直すまでの間、枠からはみ出さないようにする */
        if (resized || v->force) {
            struct wlr_box g = v->xdg->base->geometry;
            g.width = v->w, g.height = v->h;
            wlr_scene_subsurface_tree_set_clip(&v->content->node, v->bare && !v->full ? NULL : &g);
        }
    } else if (v->x11->surface && (v->force || !v->sent || v->sent_x != v->x || v->sent_y != v->y || v->sent_w != v->w || v->sent_h != v->h)) {
        wlr_xwayland_surface_configure(v->x11, v->x, v->y, v->w, v->h);
        v->sent = true;
        v->sent_x = v->x, v->sent_y = v->y, v->sent_w = v->w, v->sent_h = v->h;
    }
    v->force = false;
}

void sv_state(View *v, bool max, bool half, bool full, bool active, bool hidden)
{
    v->activated = active;
    if (v->full != full) v->full = full, v->force = true;
    if (v->xdg) {
        const struct wlr_xdg_toplevel_configure *s = &v->xdg->scheduled;
        /* 半分に寄せたものは、四方を寄せてあると知らせる。端末が、文字の大きさに合わせて縮めないように */
        const uint32_t edges = half ? WLR_EDGE_TOP | WLR_EDGE_BOTTOM | WLR_EDGE_LEFT | WLR_EDGE_RIGHT : 0;
        if (s->maximized != max) wlr_xdg_toplevel_set_maximized(v->xdg, max);
        if (s->tiled != edges) wlr_xdg_toplevel_set_tiled(v->xdg, edges);
        if (s->fullscreen != full) wlr_xdg_toplevel_set_fullscreen(v->xdg, full);
        if (s->activated != active) wlr_xdg_toplevel_set_activated(v->xdg, active);
        if (s->suspended != hidden) wlr_xdg_toplevel_set_suspended(v->xdg, hidden);
    } else {
        if ((v->x11->maximized_vert && v->x11->maximized_horz) != max) wlr_xwayland_surface_set_maximized(v->x11, max, max);
        if (v->x11->fullscreen != full) wlr_xwayland_surface_set_fullscreen(v->x11, full);
        if (v->x11->minimized != hidden) wlr_xwayland_surface_set_minimized(v->x11, hidden);
    }
    /* 全画面表示のアプリを使っている間は、パネルを隠す */
    bool any = false;
    const View *k;
    wl_list_for_each(k, &sv.views, link) if (k->id && k->full && k->activated) any = true;
    wlr_scene_node_set_enabled(&sv.top->node, !any);
}

void sv_close(View *v)
{
    if (v->xdg) wlr_xdg_toplevel_send_close(v->xdg);
    else wlr_xwayland_surface_close(v->x11);
}

/* アプリが求めた操作を、X のアプリが送るのと同じ形でウィンドウマネージャに渡す */
static void ask_state(View *v, Atom a, Atom b, bool on)
{
    if (v->id) x_message(v->id, _NET_WM_STATE, on, a, b, 0);
}

static void ask_move(View *v, int dir)
{
    int x, y;
    unsigned int mask;
    input_query(&x, &y, &mask);
    if (v->id) x_message(v->id, _NET_WM_MOVERESIZE, x, y, dir, input_button());
}

static void ask_resize(View *v, uint32_t edges)
{
    static const int8_t dir[16] = {[WLR_EDGE_TOP | WLR_EDGE_LEFT] = 0, [WLR_EDGE_TOP] = 1, [WLR_EDGE_TOP | WLR_EDGE_RIGHT] = 2,
                                   [WLR_EDGE_RIGHT] = 3, [WLR_EDGE_BOTTOM | WLR_EDGE_RIGHT] = 4, [WLR_EDGE_BOTTOM] = 5,
                                   [WLR_EDGE_BOTTOM | WLR_EDGE_LEFT] = 6, [WLR_EDGE_LEFT] = 7};
    if (edges && edges < 16) ask_move(v, dir[edges]);
}

static void ask_size(View *v, int w, int h)
{
    x_post((XEvent){.xconfigurerequest = {.type = ConfigureRequest, .window = v->id, .width = w, .height = h,
                                          .value_mask = CWWidth | CWHeight}});
}

static void close_view(View *v)
{
    if (v->id) x_gone(v);
    sv.dirty = true;
}

static void free_view(View *v)
{
    close_view(v);
    wlr_scene_node_destroy(&v->tree->node);
    wl_list_remove(&v->link);
    free(v);
}

static View *new_view(void)
{
    View *v = calloc(1, sizeof *v);
    if (!v) return NULL;
    v->tree = wlr_scene_tree_create(sv.limbo);
    v->content = wlr_scene_tree_create(v->tree);
    v->popups = wlr_scene_tree_create(v->tree);
    wl_list_insert(&sv.views, &v->link);
    return v;
}

/* ---- xdg-shell ---- */

static void on_xdg_map(struct wl_listener *l, void *data)
{
    (void)data;
    View *v = wl_container_of(l, v, map);
    const struct wlr_box g = v->xdg->base->geometry;
    open_view(v, 0, 0, g.width > 0 ? g.width : 1, g.height > 0 ? g.height : 1);
}

static void on_unmap(struct wl_listener *l, void *data)
{
    (void)data;
    View *v = wl_container_of(l, v, unmap);
    close_view(v);
}

static void decorate(View *v)
{
    struct wlr_xdg_toplevel_decoration_v1 *d = v->xdg->base->data;
    if (d) wlr_xdg_toplevel_decoration_v1_set_mode(d, wants_bare(v) ? WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE
                                                                    : WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
}

static void on_xdg_commit(struct wl_listener *l, void *data)
{
    (void)data;
    View *v = wl_container_of(l, v, commit);
    const struct wlr_xdg_surface *x = v->xdg->base;
    if (x->initial_commit) {
        decorate(v);
        wlr_xdg_toplevel_set_wm_capabilities(v->xdg, WLR_XDG_TOPLEVEL_WM_CAPABILITIES_WINDOW_MENU | WLR_XDG_TOPLEVEL_WM_CAPABILITIES_MAXIMIZE |
                                                         WLR_XDG_TOPLEVEL_WM_CAPABILITIES_FULLSCREEN | WLR_XDG_TOPLEVEL_WM_CAPABILITIES_MINIMIZE);
        wlr_xdg_toplevel_set_size(v->xdg, 0, 0);  /* 大きさはアプリが決める */
        return;
    }
    if (!v->id) return;
    read_bare(v);
    read_hints(v, true);
    const struct wlr_box g = x->geometry;
    XWin *w = x_find(v->id);
    const bool resized = g.width != v->seen_w || g.height != v->seen_h;
    v->seen_w = g.width;
    v->seen_h = g.height;
    x_covered(w, g.width >= w->w && g.height >= w->h);
    /* 求めた大きさに答え終わった後で、違う大きさになった。アプリが自分で変えたか、文字の大きさなどに合わせた */
    if (resized && wl_list_empty(&x->configure_list) && !x->configure_idle && (g.width != v->w || g.height != v->h))
        ask_size(v, g.width, g.height);
    v->force = true;  /* 切り取る範囲を合わせる */
    sv.dirty = true;
}

static void on_xdg_destroy(struct wl_listener *l, void *data)
{
    (void)data;
    View *v = wl_container_of(l, v, destroy);
    struct wl_listener *all[] = {&v->map, &v->unmap, &v->commit, &v->destroy, &v->title, &v->app_id, &v->parent, &v->move,
                                 &v->resize, &v->maximize, &v->fullscreen, &v->minimize, &v->menu};
    for (size_t i = 0; i < sizeof all / sizeof *all; i++) wl_list_remove(&all[i]->link);
    free_view(v);
}

static void on_title(struct wl_listener *l, void *data) { (void)data; View *v = wl_container_of(l, v, title); read_title(v); }
static void on_app_id(struct wl_listener *l, void *data) { (void)data; View *v = wl_container_of(l, v, app_id); read_class(v); }
static void on_parent(struct wl_listener *l, void *data) { (void)data; View *v = wl_container_of(l, v, parent); read_parent(v, true); }
static void on_move(struct wl_listener *l, void *data) { (void)data; View *v = wl_container_of(l, v, move); ask_move(v, 8); }

static void on_xdg_resize(struct wl_listener *l, void *data)
{
    View *v = wl_container_of(l, v, resize);
    ask_resize(v, ((struct wlr_xdg_toplevel_resize_event *)data)->edges);
}

static void answer(View *v)
{
    if (v->xdg->base->initialized) wlr_xdg_surface_schedule_configure(v->xdg->base);  /* 変わらなくても答える決まり */
}

static void on_xdg_maximize(struct wl_listener *l, void *data)
{
    (void)data;
    View *v = wl_container_of(l, v, maximize);
    ask_state(v, _NET_WM_STATE_MAXIMIZED_VERT, _NET_WM_STATE_MAXIMIZED_HORZ, v->xdg->requested.maximized);
    answer(v);
}

static void on_xdg_fullscreen(struct wl_listener *l, void *data)
{
    (void)data;
    View *v = wl_container_of(l, v, fullscreen);
    ask_state(v, _NET_WM_STATE_FULLSCREEN, None, v->xdg->requested.fullscreen);
    answer(v);
}

static void on_xdg_minimize(struct wl_listener *l, void *data)
{
    (void)data;
    View *v = wl_container_of(l, v, minimize);
    if (v->id && v->xdg->requested.minimized) x_message(v->id, WM_CHANGE_STATE, IconicState, 0, 0, 0);
    answer(v);
}

/* 枠を自分で描くアプリのタイトルバーが、右クリックされた。枠を右クリックしたことにする */
static void on_xdg_menu(struct wl_listener *l, void *data)
{
    View *v = wl_container_of(l, v, menu);
    const struct wlr_xdg_toplevel_show_window_menu_event *e = data;
    const XWin *w = v->id ? x_find(v->id) : NULL;
    if (!w || !w->parent) return;
    x_post((XEvent){.xbutton = {.type = ButtonPress, .window = w->parent->id, .root = DefaultRootWindow(dpy), .button = Button3,
                                .time = x_now(), .x = e->x, .y = e->y, .x_root = v->x + e->x, .y_root = v->y + e->y}});
}

static void on_new_toplevel(struct wl_listener *l, void *data)
{
    (void)l;
    View *v = new_view();
    if (!v) return;
    struct wlr_xdg_toplevel *t = v->xdg = data;
    wlr_scene_xdg_surface_create(v->content, t->base);
    struct wlr_surface *s = t->base->surface;
    LISTEN(&s->events.map, &v->map, on_xdg_map);
    LISTEN(&s->events.unmap, &v->unmap, on_unmap);
    LISTEN(&s->events.commit, &v->commit, on_xdg_commit);
    LISTEN(&t->events.destroy, &v->destroy, on_xdg_destroy);
    LISTEN(&t->events.set_title, &v->title, on_title);
    LISTEN(&t->events.set_app_id, &v->app_id, on_app_id);
    LISTEN(&t->events.set_parent, &v->parent, on_parent);
    LISTEN(&t->events.request_move, &v->move, on_move);
    LISTEN(&t->events.request_resize, &v->resize, on_xdg_resize);
    LISTEN(&t->events.request_maximize, &v->maximize, on_xdg_maximize);
    LISTEN(&t->events.request_fullscreen, &v->fullscreen, on_xdg_fullscreen);
    LISTEN(&t->events.request_minimize, &v->minimize, on_xdg_minimize);
    LISTEN(&t->events.request_show_window_menu, &v->menu, on_xdg_menu);
}

/* ---- 枠を誰が描くか ---- */

typedef struct {
    struct wlr_xdg_toplevel_decoration_v1 *d;
    struct wl_listener mode, destroy;
} Decoration;

static void on_deco_mode(struct wl_listener *l, void *data)
{
    (void)data;
    Decoration *k = wl_container_of(l, k, mode);
    View *v = view_of_xdg(k->d->toplevel);
    if (!v || !k->d->toplevel->base->initialized) return;  /* 最初の commit で答える */
    decorate(v);
    read_bare(v);
}

static void on_deco_destroy(struct wl_listener *l, void *data)
{
    (void)data;
    Decoration *k = wl_container_of(l, k, destroy);
    if (k->d->toplevel->base->data == k->d) k->d->toplevel->base->data = NULL;
    wl_list_remove(&k->mode.link);
    wl_list_remove(&k->destroy.link);
    free(k);
}

static void on_new_decoration(struct wl_listener *l, void *data)
{
    (void)l;
    Decoration *k = calloc(1, sizeof *k);
    if (!k) return;
    k->d = data;
    k->d->toplevel->base->data = k->d;
    LISTEN(&k->d->events.request_mode, &k->mode, on_deco_mode);
    LISTEN(&k->d->events.destroy, &k->destroy, on_deco_destroy);
    on_deco_mode(&k->mode, NULL);
}

/* ---- アプリが開くメニューなど ---- */

typedef struct {
    struct wlr_xdg_popup *popup;
    struct wlr_scene_tree *tree;
    struct wl_listener commit, reposition, destroy;
} Popup;

static void fit_popup(Popup *p)
{
    int x, y;
    struct wlr_scene_tree *at = p->tree->node.parent;
    /* 一番上の親の左上の、画面での位置 */
    struct wlr_xdg_popup *top = p->popup;
    while (top->parent) {
        struct wlr_xdg_popup *up = wlr_xdg_popup_try_from_wlr_surface(top->parent);
        if (!up) break;
        at = ((struct wlr_scene_tree *)up->base->data)->node.parent;
        top = up;
    }
    wlr_scene_node_coords(&at->node, &x, &y);
    const Rect m = monitor_at(x + p->popup->scheduled.geometry.x, y + p->popup->scheduled.geometry.y);
    const struct wlr_box box = {m.x - x, m.y - y, m.w, m.h};
    wlr_xdg_popup_unconstrain_from_box(p->popup, &box);
}

static void on_popup_commit(struct wl_listener *l, void *data)
{
    (void)data;
    Popup *p = wl_container_of(l, p, commit);
    if (p->popup->base->initial_commit) fit_popup(p);
    sv.dirty = true;
}

static void on_popup_reposition(struct wl_listener *l, void *data)
{
    (void)data;
    Popup *p = wl_container_of(l, p, reposition);
    fit_popup(p);
}

static void on_popup_destroy(struct wl_listener *l, void *data)
{
    (void)data;
    Popup *p = wl_container_of(l, p, destroy);
    wl_list_remove(&p->commit.link);
    wl_list_remove(&p->reposition.link);
    wl_list_remove(&p->destroy.link);
    free(p);
    sv.dirty = true;
}

static void add_popup(struct wlr_xdg_popup *x, struct wlr_scene_tree *parent)
{
    Popup *p = calloc(1, sizeof *p);
    if (!p) return;
    p->popup = x;
    p->tree = wlr_scene_xdg_surface_create(parent, x->base);
    x->base->data = p->tree;
    LISTEN(&x->base->surface->events.commit, &p->commit, on_popup_commit);
    LISTEN(&x->events.reposition, &p->reposition, on_popup_reposition);
    LISTEN(&x->events.destroy, &p->destroy, on_popup_destroy);
}

static void on_new_popup(struct wl_listener *l, void *data)
{
    (void)l;
    struct wlr_xdg_popup *x = data;
    const struct wlr_xdg_surface *up = x->parent ? wlr_xdg_surface_try_from_wlr_surface(x->parent) : NULL;
    if (!up) return;  /* パネルのものは on_layer_popup で */
    const View *v = up->role == WLR_XDG_SURFACE_ROLE_TOPLEVEL ? view_of_xdg(up->toplevel) : NULL;
    if (v) add_popup(x, v->popups);
    else if (up->role == WLR_XDG_SURFACE_ROLE_POPUP && up->data) add_popup(x, up->data);
}

/* ---- Xwayland ---- */

static void on_x11_map(struct wl_listener *l, void *data)
{
    (void)data;
    View *v = wl_container_of(l, v, map);
    wlr_scene_subsurface_tree_create(v->content, v->x11->surface);
    wlr_scene_node_for_each_buffer(&v->content->node, nearest, NULL);  /* 付属アプリのドットの角を残す */
    if (v->x11->override_redirect) {  /* メニューなど。アプリが置いた場所に出す */
        wlr_scene_node_reparent(&v->tree->node, sv.popup);
        wlr_scene_node_set_position(&v->tree->node, v->x11->x, v->x11->y);
        if (wlr_xwayland_surface_override_redirect_wants_focus(v->x11)) sv.focus_dirty = true;
        sv.dirty = true;
        return;
    }
    open_view(v, v->x11->x, v->x11->y, v->x11->width, v->x11->height);
}

static void on_x11_unmap(struct wl_listener *l, void *data)
{
    (void)data;
    View *v = wl_container_of(l, v, unmap);
    close_view(v);
    wlr_scene_node_reparent(&v->tree->node, sv.limbo);
    struct wlr_scene_node *n, *t;
    wl_list_for_each_safe(n, t, &v->content->children, link) wlr_scene_node_destroy(n);
}

static void on_x11_commit(struct wl_listener *l, void *data)
{
    (void)data;
    View *v = wl_container_of(l, v, commit);
    XWin *w = v->id ? x_find(v->id) : NULL;
    if (!w) return;
    const struct wlr_surface_state *s = &v->x11->surface->current;
    x_covered(w, s->width >= w->w && s->height >= w->h);
    sv.dirty = true;
}

static void on_x11_associate(struct wl_listener *l, void *data)
{
    (void)data;
    View *v = wl_container_of(l, v, associate);
    LISTEN(&v->x11->surface->events.map, &v->map, on_x11_map);
    LISTEN(&v->x11->surface->events.unmap, &v->unmap, on_x11_unmap);
    LISTEN(&v->x11->surface->events.commit, &v->commit, on_x11_commit);
}

static void on_x11_dissociate(struct wl_listener *l, void *data)
{
    (void)data;
    View *v = wl_container_of(l, v, dissociate);
    close_view(v);
    UNLISTEN(&v->map);
    UNLISTEN(&v->unmap);
    UNLISTEN(&v->commit);
}

static void on_x11_configure(struct wl_listener *l, void *data)
{
    View *v = wl_container_of(l, v, configure);
    const struct wlr_xwayland_surface_configure_event *e = data;
    if (!v->id) {
        wlr_xwayland_surface_configure(v->x11, e->x, e->y, e->width, e->height);
        return;
    }
    x_post((XEvent){.xconfigurerequest = {.type = ConfigureRequest, .window = v->id, .x = e->x, .y = e->y, .width = e->width,
                                          .height = e->height, .value_mask = e->mask & (CWX | CWY | CWWidth | CWHeight)}});
}

static void on_x11_geometry(struct wl_listener *l, void *data)
{
    (void)data;
    View *v = wl_container_of(l, v, geometry);
    if (v->id || !v->x11->override_redirect) return;
    wlr_scene_node_set_position(&v->tree->node, v->x11->x, v->x11->y);
    sv.dirty = true;
}

static void on_x11_hints(struct wl_listener *l, void *data)
{
    (void)data;
    View *v = wl_container_of(l, v, hints);
    XWin *w = v->id ? x_find(v->id) : NULL;
    if (!w) return;
    const bool input = wlr_xwayland_surface_icccm_input_model(v->x11) != WLR_ICCCM_INPUT_MODEL_NONE;
    if (w->input != input) w->input = input, x_prop_changed(v->id, XA_WM_HINTS);
    read_hints(v, true);
}

static void on_x11_type(struct wl_listener *l, void *data) { (void)data; View *v = wl_container_of(l, v, type); if (v->id) read_x11_type(v); }
static void on_x11_deco(struct wl_listener *l, void *data) { (void)data; View *v = wl_container_of(l, v, decorations); if (v->id) read_bare(v); }
static void on_x11_strut(struct wl_listener *l, void *data) { (void)data; View *v = wl_container_of(l, v, strut); if (v->id) read_x11_strut(v); }

static void on_x11_resize(struct wl_listener *l, void *data)
{
    View *v = wl_container_of(l, v, resize);
    ask_resize(v, ((struct wlr_xwayland_resize_event *)data)->edges);
}

static void on_x11_maximize(struct wl_listener *l, void *data)
{
    (void)data;
    View *v = wl_container_of(l, v, maximize);
    ask_state(v, _NET_WM_STATE_MAXIMIZED_VERT, _NET_WM_STATE_MAXIMIZED_HORZ, v->x11->maximized_vert && v->x11->maximized_horz);
}

static void on_x11_fullscreen(struct wl_listener *l, void *data)
{
    (void)data;
    View *v = wl_container_of(l, v, fullscreen);
    ask_state(v, _NET_WM_STATE_FULLSCREEN, None, v->x11->fullscreen);
}

static void on_x11_minimize(struct wl_listener *l, void *data)
{
    View *v = wl_container_of(l, v, minimize);
    if (v->id && ((struct wlr_xwayland_minimize_event *)data)->minimize) x_message(v->id, WM_CHANGE_STATE, IconicState, 0, 0, 0);
}

static void on_x11_activate(struct wl_listener *l, void *data)
{
    (void)data;
    View *v = wl_container_of(l, v, activate);
    if (v->id) x_message(v->id, _NET_ACTIVE_WINDOW, 0, 0, 0, 0);
}

static void on_x11_close(struct wl_listener *l, void *data)
{
    (void)data;
    View *v = wl_container_of(l, v, close);
    if (v->id) x_message(v->id, _NET_CLOSE_WINDOW, 0, 0, 0, 0);
}

static void on_x11_destroy(struct wl_listener *l, void *data)
{
    (void)data;
    View *v = wl_container_of(l, v, destroy);
    struct wl_listener *all[] = {&v->map, &v->unmap, &v->commit, &v->destroy, &v->associate, &v->dissociate, &v->configure,
                                 &v->geometry, &v->title, &v->app_id, &v->parent, &v->hints, &v->type, &v->decorations, &v->strut,
                                 &v->move, &v->resize, &v->maximize, &v->fullscreen, &v->minimize, &v->activate, &v->close};
    for (size_t i = 0; i < sizeof all / sizeof *all; i++) wl_list_remove(&all[i]->link);
    free_view(v);
}

static void on_new_x11(struct wl_listener *l, void *data)
{
    (void)l;
    View *v = new_view();
    if (!v) return;
    struct wlr_xwayland_surface *x = v->x11 = data;
    wl_list_init(&v->map.link);
    wl_list_init(&v->unmap.link);
    wl_list_init(&v->commit.link);
    LISTEN(&x->events.associate, &v->associate, on_x11_associate);
    LISTEN(&x->events.dissociate, &v->dissociate, on_x11_dissociate);
    LISTEN(&x->events.destroy, &v->destroy, on_x11_destroy);
    LISTEN(&x->events.request_configure, &v->configure, on_x11_configure);
    LISTEN(&x->events.set_geometry, &v->geometry, on_x11_geometry);
    LISTEN(&x->events.set_title, &v->title, on_title);
    LISTEN(&x->events.set_class, &v->app_id, on_app_id);
    LISTEN(&x->events.set_parent, &v->parent, on_parent);
    LISTEN(&x->events.set_hints, &v->hints, on_x11_hints);
    LISTEN(&x->events.set_window_type, &v->type, on_x11_type);
    LISTEN(&x->events.set_decorations, &v->decorations, on_x11_deco);
    LISTEN(&x->events.set_strut_partial, &v->strut, on_x11_strut);
    LISTEN(&x->events.request_move, &v->move, on_move);
    LISTEN(&x->events.request_resize, &v->resize, on_x11_resize);
    LISTEN(&x->events.request_maximize, &v->maximize, on_x11_maximize);
    LISTEN(&x->events.request_fullscreen, &v->fullscreen, on_x11_fullscreen);
    LISTEN(&x->events.request_minimize, &v->minimize, on_x11_minimize);
    LISTEN(&x->events.request_activate, &v->activate, on_x11_activate);
    LISTEN(&x->events.request_close, &v->close, on_x11_close);
}

static void on_x11_ready(struct wl_listener *l, void *data)
{
    (void)l, (void)data;
    wlr_xwayland_set_seat(sv.xwayland, sv.seat);
    tell_x11_arrow();
}

/* Xwayland の中の重なり順を、画面に合わせる。クリックがどのウィンドウに当たるかを、X サーバーも調べるため */
static void restack_x11(void)
{
    struct wlr_scene_node *n;
    wl_list_for_each(n, &sv.stack->children, link) {
        const XWin *frame = n->data;
        if (!frame || !frame->mapped || !frame->tree) continue;
        struct wlr_scene_node *c;
        wl_list_for_each(c, &frame->tree->children, link) {
            const XWin *w = c->data;
            if (w && w->view && w->view->x11 && w->view->x11->surface) wlr_xwayland_surface_restack(w->view->x11, NULL, XCB_STACK_MODE_ABOVE);
        }
    }
    View *v;
    wl_list_for_each_reverse(v, &sv.views, link)
        if (v->x11 && v->x11->override_redirect && v->x11->surface && v->x11->surface->mapped)
            wlr_xwayland_surface_restack(v->x11, NULL, XCB_STACK_MODE_ABOVE);
}

/* ---- パネルなど (layer-shell) ---- */

typedef struct {
    struct wl_list link;
    struct wlr_layer_surface_v1 *surface;
    struct wlr_scene_layer_surface_v1 *scene;
    struct wl_listener map, unmap, commit, destroy, popup;
} Layer;

static struct wl_list layers;
static struct wlr_layer_surface_v1 *layer_focus;  /* クリックされてキー入力を受け取っているもの */

static struct wlr_scene_tree *layer_tree(enum zwlr_layer_shell_v1_layer l)
{
    switch (l) {
    case ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND: return sv.background;
    case ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM: return sv.bottom;
    case ZWLR_LAYER_SHELL_V1_LAYER_TOP: return sv.top;
    default: return sv.overlay;
    }
}

static void arrange_layers(Output *s)
{
    struct wlr_box full, usable;
    wlr_output_layout_get_box(sv.layout, s->out, &full);
    if (wlr_box_empty(&full)) return;
    usable = full;
    for (int pass = 0; pass < 2; pass++) {  /* 場所を取るパネルを先に置く */
        Layer *k;
        wl_list_for_each(k, &layers, link) {
            if (k->surface->output != s->out || !k->surface->initialized || (k->surface->current.exclusive_zone > 0) != !pass) continue;
            wlr_scene_layer_surface_v1_configure(k->scene, &full, &usable);
        }
    }
    const bool changed = memcmp(&usable, &s->usable, sizeof usable);
    s->full = full;
    s->usable = usable;
    if (changed && dpy) x_screens_changed();
    sv.dirty = true;
}

void wayland_clip(Rect m, int *l, int *t, int *r, int *b)
{
    const Output *s;
    wl_list_for_each(s, &sv.screens, link) {
        if (s->full.x != m.x || s->full.y != m.y || s->full.width != m.w || s->full.height != m.h) continue;
        const struct wlr_box *u = &s->usable;
        if (u->x > *l && u->x > m.x) *l = u->x;
        if (u->y > *t) *t = u->y;
        if (u->x + u->width < *r) *r = u->x + u->width;
        if (u->y + u->height < *b) *b = u->y + u->height;
        return;
    }
}

static void on_layer_map(struct wl_listener *l, void *data)
{
    (void)l, (void)data;
    sv.dirty = sv.focus_dirty = true;
}

static void on_layer_unmap(struct wl_listener *l, void *data)
{
    (void)data;
    Layer *k = wl_container_of(l, k, unmap);
    if (layer_focus == k->surface) layer_focus = NULL;
    sv.dirty = sv.focus_dirty = true;
}

static void on_layer_commit(struct wl_listener *l, void *data)
{
    (void)data;
    Layer *k = wl_container_of(l, k, commit);
    const uint32_t what = k->surface->current.committed;
    if (!k->surface->initial_commit && !what) return;
    if (what & WLR_LAYER_SURFACE_V1_STATE_LAYER) wlr_scene_node_reparent(&k->scene->tree->node, layer_tree(k->surface->current.layer));
    if (what & WLR_LAYER_SURFACE_V1_STATE_KEYBOARD_INTERACTIVITY) sv.focus_dirty = true;
    Output *s = k->surface->output ? screen_of(k->surface->output) : NULL;
    if (s) arrange_layers(s);
}

static void on_layer_destroy(struct wl_listener *l, void *data)
{
    (void)data;
    Layer *k = wl_container_of(l, k, destroy);
    Output *s = k->surface->output ? screen_of(k->surface->output) : NULL;
    if (layer_focus == k->surface) layer_focus = NULL;
    wl_list_remove(&k->map.link);
    wl_list_remove(&k->unmap.link);
    wl_list_remove(&k->commit.link);
    wl_list_remove(&k->destroy.link);
    wl_list_remove(&k->popup.link);
    wl_list_remove(&k->link);
    free(k);
    if (s) arrange_layers(s);
    sv.focus_dirty = true;
}

static void on_layer_popup(struct wl_listener *l, void *data)
{
    Layer *k = wl_container_of(l, k, popup);
    add_popup(data, k->scene->tree);
}

static void on_new_layer(struct wl_listener *l, void *data)
{
    (void)l;
    struct wlr_layer_surface_v1 *x = data;
    if (!x->output) {  /* ポインターのある画面に出す */
        x->output = wlr_output_layout_output_at(sv.layout, sv.cursor->x, sv.cursor->y);
        if (!x->output && !wl_list_empty(&sv.screens)) x->output = ((Output *)wl_container_of(sv.screens.next, (Output *)0, link))->out;
    }
    Layer *k = x->output ? calloc(1, sizeof *k) : NULL;
    if (!k) {
        wlr_layer_surface_v1_destroy(x);
        return;
    }
    k->surface = x;
    k->scene = wlr_scene_layer_surface_v1_create(layer_tree(x->pending.layer), x);
    LISTEN(&x->surface->events.map, &k->map, on_layer_map);
    LISTEN(&x->surface->events.unmap, &k->unmap, on_layer_unmap);
    LISTEN(&x->surface->events.commit, &k->commit, on_layer_commit);
    LISTEN(&x->events.destroy, &k->destroy, on_layer_destroy);
    LISTEN(&x->events.new_popup, &k->popup, on_layer_popup);
    wl_list_insert(layers.prev, &k->link);
}

void sv_layer_clicked(struct wlr_surface *s)
{
    struct wlr_layer_surface_v1 *x = wlr_layer_surface_v1_try_from_wlr_surface(wlr_surface_get_root_surface(s));
    if (!x || !x->current.keyboard_interactive) return;
    layer_focus = x;
    sv.focus_dirty = true;
}

/* キー入力をすべて受け取るパネル (fuzzel など) */
static struct wlr_surface *layer_keys(void)
{
    Layer *k;
    wl_list_for_each_reverse(k, &layers, link)
        if (k->surface->surface->mapped && k->surface->current.layer >= ZWLR_LAYER_SHELL_V1_LAYER_TOP &&
            k->surface->current.keyboard_interactive == ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE)
            return k->surface->surface;
    return layer_focus && layer_focus->surface->mapped ? layer_focus->surface : NULL;
}

/* ---- 画面のロック ---- */

typedef struct {
    struct wlr_session_lock_surface_v1 *surface;
    struct wlr_scene_buffer *hint;    /* パスワードを求める案内 */
    struct wl_listener destroy, map;
} LockSurface;

static struct wlr_session_lock_v1 *lock;
static struct wl_listener lock_surface, lock_unlock, lock_destroy;
static struct wlr_scene_rect *curtain;

struct wlr_surface *sv_lock_surface(void)
{
    struct wlr_session_lock_surface_v1 *s;
    if (lock) wl_list_for_each(s, &lock->surfaces, link) if (s->surface->mapped) return s->surface;
    return NULL;
}

static void on_lock_surface_map(struct wl_listener *l, void *data)
{
    (void)l, (void)data;
    sv.dirty = sv.focus_dirty = true;
}

static void on_lock_surface_destroy(struct wl_listener *l, void *data)
{
    (void)data;
    LockSurface *k = wl_container_of(l, k, destroy);
    if (k->hint) wlr_scene_node_destroy(&k->hint->node);
    wl_list_remove(&k->destroy.link);
    wl_list_remove(&k->map.link);
    free(k);
    sv.focus_dirty = true;
}

static bool click_through(struct wlr_scene_buffer *b, double *x, double *y) { (void)b, (void)x, (void)y; return false; }

/* swaylock は無地の画面を出すだけで、パスワードを打てばよいことが分からないので、案内を重ねて出す */
static struct wlr_scene_buffer *lock_hint(struct wl_client *c, struct wlr_box b)
{
    static const char msg[] = "ロック中です。パスワードを入力して Enter を押してください";
    pid_t pid;
    char path[64], name[32] = "";
    wl_client_get_credentials(c, &pid, NULL, NULL);
    snprintf(path, sizeof path, "/proc/%d/comm", (int)pid);
    FILE *f = fopen(path, "re");
    if (f) {
        if (!fgets(name, sizeof name, f)) *name = 0;
        fclose(f);
    }
    if (strcmp(name, "swaylock\n")) return NULL;  /* ほかのロックのプログラムは、自分で案内を出す */

    Canvas v = canvas_new(text_width(msg) + 32, 32, L);
    draw_box(&v, 0, 0, v.w - 1, v.h - 1, L);
    text(&v, 16, 10, v.w, msg, K);
    const int w = v.w * scale, h = v.h * scale;
    const Pixmap pm = XCreatePixmap(dpy, root, w, h, 24);
    blit(&v, pm, 0, 0, 0);
    canvas_free(&v);
    Pixels *p = pixels_new(w, h, false);
    memcpy(p->data, x_find(pm)->pix, (size_t)w * h * 4);
    XFreePixmap(dpy, pm);
    struct wlr_scene_buffer *n = wlr_scene_buffer_create(sv.lock, &p->base);
    wlr_buffer_drop(&p->base);
    if (!n) return NULL;
    wlr_scene_buffer_set_filter_mode(n, WLR_SCALE_FILTER_NEAREST);
    n->point_accepts_input = click_through;
    wlr_scene_node_set_position(&n->node, b.x + (b.width - w) / 2, b.y + b.height * 3 / 4 - h / 2);  /* 中央の輪の下 */
    return n;
}

static void on_lock_surface(struct wl_listener *l, void *data)
{
    (void)l;
    struct wlr_session_lock_surface_v1 *s = data;
    LockSurface *k = calloc(1, sizeof *k);
    if (!k) return;
    struct wlr_box b;
    wlr_output_layout_get_box(sv.layout, s->output, &b);
    struct wlr_scene_tree *t = wlr_scene_subsurface_tree_create(sv.lock, s->surface);
    wlr_scene_node_set_position(&t->node, b.x, b.y);
    wlr_session_lock_surface_v1_configure(s, b.width, b.height);
    k->surface = s;
    k->hint = lock_hint(wl_resource_get_client(s->resource), b);
    LISTEN(&s->surface->events.map, &k->map, on_lock_surface_map);
    LISTEN(&s->events.destroy, &k->destroy, on_lock_surface_destroy);
}

static void forget_lock(void)
{
    wl_list_remove(&lock_surface.link);
    wl_list_remove(&lock_unlock.link);
    wl_list_remove(&lock_destroy.link);
    lock = NULL;
    sv.focus_dirty = sv.dirty = true;
}

static void on_unlock(struct wl_listener *l, void *data)
{
    (void)l, (void)data;
    sv.locked = false;
    wlr_scene_node_set_enabled(&sv.lock->node, false);
    sv.focus_dirty = sv.dirty = true;
}

/* 解除しないまま終わったときは、ロックしたままにする。もう一度ロックのプログラムを起動すれば解除できる */
static void on_lock_destroy(struct wl_listener *l, void *data) { (void)l, (void)data; forget_lock(); }

static void on_new_lock(struct wl_listener *l, void *data)
{
    (void)l;
    struct wlr_session_lock_v1 *n = data;
    if (lock) {
        wlr_session_lock_v1_destroy(n);
        return;
    }
    lock = n;
    static const float black[4] = {0, 0, 0, 1};
    if (!curtain) curtain = wlr_scene_rect_create(sv.lock, 65536, 65536, black);
    wlr_scene_node_set_position(&curtain->node, -32768, -32768);
    wlr_scene_node_lower_to_bottom(&curtain->node);
    wlr_scene_node_set_enabled(&sv.lock->node, true);
    sv.locked = true;
    wlr_seat_pointer_notify_clear_focus(sv.seat);
    LISTEN(&lock->events.new_surface, &lock_surface, on_lock_surface);
    LISTEN(&lock->events.unlock, &lock_unlock, on_unlock);
    LISTEN(&lock->events.destroy, &lock_destroy, on_lock_destroy);
    wlr_session_lock_v1_send_locked(lock);
    sv.focus_dirty = sv.dirty = true;
}

/* ---- クリップボードとドラッグ ---- */

static void on_set_selection(struct wl_listener *l, void *data)
{
    (void)l;
    const struct wlr_seat_request_set_selection_event *e = data;
    wlr_seat_set_selection(sv.seat, e->source, e->serial);
}

static void on_set_primary(struct wl_listener *l, void *data)
{
    (void)l;
    const struct wlr_seat_request_set_primary_selection_event *e = data;
    wlr_seat_set_primary_selection(sv.seat, e->source, e->serial);
}

static void on_request_drag(struct wl_listener *l, void *data)
{
    (void)l;
    const struct wlr_seat_request_start_drag_event *e = data;
    if (wlr_seat_validate_pointer_grab_serial(sv.seat, e->origin, e->serial)) wlr_seat_start_pointer_drag(sv.seat, e->drag, e->serial);
    else wlr_data_source_destroy(e->drag->source);
}

static void on_start_drag(struct wl_listener *l, void *data)
{
    (void)l;
    struct wlr_drag *d = data;
    if (d->icon) wlr_scene_drag_icon_create(sv.drag, d->icon);
}

/* 別のアプリのリンクを開いたときなど、アプリがウィンドウを前に出すよう求めた */
static void on_activation(struct wl_listener *l, void *data)
{
    (void)l;
    const struct wlr_xdg_activation_v1_request_activate_event *e = data;
    const struct wlr_xdg_toplevel *t = wlr_xdg_toplevel_try_from_wlr_surface(e->surface);
    const View *v = t && e->token->seat ? view_of_xdg(t) : NULL;  /* 利用者の操作から始まったものだけ */
    if (v && v->id) x_message(v->id, _NET_ACTIVE_WINDOW, 0, 0, 0, 0);
}

/* ---- まとめて反映する ---- */

static void refocus(void)
{
    static struct wlr_xwayland_surface *last;
    struct wlr_surface *s = NULL;
    const View *v = NULL;
    sv.focus_dirty = false;
    if (sv.locked) s = sv_lock_surface();
    else if (!(s = layer_keys())) {
        v = view_by_id(xs.focus);
        s = v ? surface_of(v) : NULL;
    }
    struct wlr_xwayland_surface *x = v ? v->x11 : NULL;
    const View *k;
    bool alive = false;
    wl_list_for_each(k, &sv.views, link) if (last && k->x11 == last) alive = true;
    if (!alive) last = NULL;
    if (last && last != x && last->surface) wlr_xwayland_surface_activate(last, false);
    if (x && x != last) wlr_xwayland_surface_activate(x, true);
    last = x;
    input_focus(s);
}

/* ウィンドウマネージャがしたことを、アプリと画面に反映する */
void sv_flush(void)
{
    if (sv.dirty) {
        sv.dirty = false;
        View *v;
        wl_list_for_each(v, &sv.views, link) sync_view(v);
        wlr_scene_node_set_position(&sv.drag->node, (int)sv.cursor->x, (int)sv.cursor->y);
        input_rebase();
        ime_moved();
        input_check_idle();
    }
    if (sv.order_dirty) {
        sv.order_dirty = false;
        if (sv.xwayland && sv.xwayland->xwm) restack_x11();
    }
    if (sv.focus_dirty) refocus();
    if (sv.seat->drag) wlr_scene_node_set_position(&sv.drag->node, (int)sv.cursor->x, (int)sv.cursor->y);
    wl_event_loop_dispatch_idle(sv.loop);
    wl_display_flush_clients(sv.display);
}

typedef struct { const struct wlr_surface *s; int x, y; bool found; } Search;

static void compare(struct wlr_scene_buffer *b, int x, int y, void *data)
{
    Search *k = data;
    const struct wlr_scene_surface *s = wlr_scene_surface_try_from_buffer(b);
    if (s && s->surface == k->s) k->x = x, k->y = y, k->found = true;
}

/* s の左上の、画面での位置 */
bool sv_surface_at(struct wlr_surface *s, int *x, int *y)
{
    Search k = {.s = s};
    wlr_scene_node_for_each_buffer(&sv.scene->tree.node, compare, &k);
    *x = k.x, *y = k.y;
    return k.found;
}

/* ---- 開始と終了 ---- */

int sv_loop_fd(void) { return wl_event_loop_get_fd(sv.loop); }

/* 付属アプリは、X 版の s-x-window が受け持つ。同じフォルダーか PATH にあるものを使う */
const char *wayland_x_program(void)
{
    static char path[4200];
    if (*path) return path;
    char self[4096];
    const ssize_t n = readlink("/proc/self/exe", self, sizeof self - 1);
    if (n > 0) {
        self[n] = 0;
        char *slash = strrchr(self, '/');
        if (slash) *slash = 0;
        snprintf(path, sizeof path, "%s/s-x-window", self);
        if (!access(path, X_OK)) return path;
    }
    for (const char *p = getenv("PATH"); p && *p; p += strcspn(p, ":"), p += *p == ':') {
        snprintf(path, sizeof path, "%.*s/s-x-window", (int)strcspn(p, ":"), p);
        if (!access(path, X_OK)) return path;
    }
    return strcpy(path, "s-x-window");
}

int wayland_app(char **argv)
{
    execvp(wayland_x_program(), argv);
    fprintf(stderr, "s-x-window: %s: %s\n", wayland_x_program(), strerror(errno));
    return 1;
}

/* Xwayland の起動に使うプロセスは、wlroots が自分で待つ。先に片付けると、Xwayland を起動できなかったとみなされる */
pid_t wayland_reap(int *status)
{
    siginfo_t i = {0};
    if (waitid(P_ALL, 0, &i, WEXITED | WNOHANG | WNOWAIT) || !i.si_pid) return 0;
    if (sv.xwayland && sv.xwayland->server && i.si_pid == sv.xwayland->server->pid) return 0;
    return waitpid(i.si_pid, status, WNOHANG);
}

static void ignore(int n) { (void)n; }

static struct wlr_scene_tree *layer(void) { return wlr_scene_tree_create(&sv.scene->tree); }

bool sv_start(void)
{
    wlr_log_init(getenv("SXW_DEBUG") ? WLR_DEBUG : WLR_ERROR, NULL);
    /* 読み手のいないパイプに書いても終わらないようにする。SIG_IGN だと、起動するアプリにも引き継がれてしまう */
    sigaction(SIGPIPE, &(struct sigaction){.sa_handler = ignore, .sa_flags = SA_RESTART}, NULL);
    wl_list_init(&sv.views);
    wl_list_init(&sv.screens);
    wl_list_init(&layers);
    sv.display = wl_display_create();
    sv.loop = wl_display_get_event_loop(sv.display);
    if (!(backend = wlr_backend_autocreate(sv.loop, &sv.session))) return false;
    if (!(renderer = wlr_renderer_autocreate(backend))) return false;
    wlr_renderer_init_wl_display(renderer, sv.display);
    if (!(allocator = wlr_allocator_autocreate(backend, renderer))) return false;

    sv.layout = wlr_output_layout_create(sv.display);
    sv.scene = wlr_scene_create();
    scene_layout = wlr_scene_attach_output_layout(sv.scene, sv.layout);
    sv.limbo = layer();
    wlr_scene_node_set_enabled(&sv.limbo->node, false);
    sv.wall = layer(), sv.background = layer(), sv.bottom = layer(), sv.stack = layer(), sv.top = layer(), sv.popup = layer();
    sv.overlay = layer(), sv.over = layer(), sv.ime = layer(), sv.drag = layer(), sv.lock = layer();
    wlr_scene_node_set_enabled(&sv.lock->node, false);

    compositor = wlr_compositor_create(sv.display, 6, renderer);
    wlr_subcompositor_create(sv.display);
    wlr_data_device_manager_create(sv.display);
    wlr_primary_selection_v1_device_manager_create(sv.display);
    wlr_data_control_manager_v1_create(sv.display);
    wlr_ext_data_control_manager_v1_create(sv.display, 1);
    wlr_viewporter_create(sv.display);
    wlr_single_pixel_buffer_manager_v1_create(sv.display);
    wlr_fractional_scale_manager_v1_create(sv.display, 1);
    wlr_presentation_create(sv.display, backend, 2);
    wlr_screencopy_manager_v1_create(sv.display);
    wlr_ext_image_copy_capture_manager_v1_create(sv.display, 1);
    wlr_ext_output_image_capture_source_manager_v1_create(sv.display, 1);
    wlr_xdg_output_manager_v1_create(sv.display, sv.layout);

    sv.seat = wlr_seat_create(sv.display, "seat0");
    sv.cursor = wlr_cursor_create();
    wlr_cursor_attach_output_layout(sv.cursor, sv.layout);
    LISTEN(&sv.seat->events.request_set_selection, &set_selection, on_set_selection);
    LISTEN(&sv.seat->events.request_set_primary_selection, &set_primary, on_set_primary);
    LISTEN(&sv.seat->events.request_start_drag, &request_drag, on_request_drag);
    LISTEN(&sv.seat->events.start_drag, &start_drag, on_start_drag);
    input_start(backend);
    ime_start();

    xdg_shell = wlr_xdg_shell_create(sv.display, 6);
    LISTEN(&xdg_shell->events.new_toplevel, &new_toplevel, on_new_toplevel);
    LISTEN(&xdg_shell->events.new_popup, &new_popup, on_new_popup);
    struct wlr_xdg_decoration_manager_v1 *d = wlr_xdg_decoration_manager_v1_create(sv.display);
    LISTEN(&d->events.new_toplevel_decoration, &new_decoration, on_new_decoration);
    kde_decorations = wlr_server_decoration_manager_create(sv.display);
    wlr_server_decoration_manager_set_default_mode(kde_decorations, WLR_SERVER_DECORATION_MANAGER_MODE_SERVER);
    layer_shell = wlr_layer_shell_v1_create(sv.display, 4);
    LISTEN(&layer_shell->events.new_surface, &new_layer, on_new_layer);
    struct wlr_xdg_activation_v1 *a = wlr_xdg_activation_v1_create(sv.display);
    LISTEN(&a->events.request_activate, &activation, on_activation);
    struct wlr_session_lock_manager_v1 *m = wlr_session_lock_manager_v1_create(sv.display);
    LISTEN(&m->events.new_lock, &new_lock, on_new_lock);

    output_manager = wlr_output_manager_v1_create(sv.display);
    LISTEN(&output_manager->events.apply, &output_apply, on_output_apply);
    LISTEN(&output_manager->events.test, &output_test, on_output_test);
    struct wlr_output_power_manager_v1 *p = wlr_output_power_manager_v1_create(sv.display);
    LISTEN(&p->events.set_mode, &output_power, on_output_power);
    LISTEN(&sv.layout->events.change, &layout_change, on_layout_change);
    LISTEN(&backend->events.new_output, &new_output, on_new_output);

    sv.xwayland = wlr_xwayland_create(sv.display, compositor, true);  /* X のアプリが初めて開くまで起動しない */
    if (sv.xwayland) {
        LISTEN(&sv.xwayland->events.new_surface, &new_x11, on_new_x11);
        LISTEN(&sv.xwayland->events.ready, &x11_ready, on_x11_ready);
    } else {
        fputs("s-x-window: Xwayland を使えない。X のアプリと付属アプリは開けない\n", stderr);
    }

    const char *socket = wl_display_add_socket_auto(sv.display);
    if (!socket || !wlr_backend_start(backend)) return false;
    setenv("WAYLAND_DISPLAY", socket, 1);
    if (sv.xwayland) setenv("DISPLAY", sv.xwayland->display_name, 1);
    else unsetenv("DISPLAY");
    setenv("XDG_SESSION_TYPE", "wayland", 1);
    /* X 版の中から起動したときに引き継ぐもの。アプリに Wayland を使わせる */
    const char *gdk = getenv("GDK_BACKEND"), *qt = getenv("QT_QPA_PLATFORM");
    if (gdk && !strcmp(gdk, "x11")) unsetenv("GDK_BACKEND");
    if (qt && !strcmp(qt, "xcb")) unsetenv("QT_QPA_PLATFORM");
    if (sv.session) {  /* ほかの画面の中で試しているときは、その画面の環境を変えない */
        setenv("XDG_CURRENT_DESKTOP", "S-X-Window", 1);
        spawn("command -v dbus-update-activation-environment >/dev/null && exec dbus-update-activation-environment "
              "--systemd WAYLAND_DISPLAY DISPLAY XDG_SESSION_TYPE XDG_CURRENT_DESKTOP 2>/dev/null");
    }
    return true;
}

/* アプリとの接続を切り、画面を端末に返す。残りのメモリは、プロセスが終わるときに消える */
void sv_stop(void)
{
    wl_display_destroy_clients(sv.display);
    if (sv.xwayland) {
        wl_list_remove(&new_x11.link);
        wl_list_remove(&x11_ready.link);
        wlr_xwayland_destroy(sv.xwayland);
        sv.xwayland = NULL;
    }
    input_stop();
    ime_stop();
    wl_list_remove(&layout_change.link);
    wl_list_remove(&new_output.link);
    wlr_backend_destroy(backend);
}
