/* 日本語入力。アプリ (text-input-v3) と、fcitx5 などのプログラム (input-method-v2) の間を中継する */
#include "wl.h"
#include <stdlib.h>
#include <wlr/types/wlr_input_method_v2.h>
#include <wlr/types/wlr_text_input_v3.h>

typedef struct {
    struct wl_list link;
    struct wlr_text_input_v3 *ti;
    struct wl_listener enable, commit, disable, destroy;
} Text;

typedef struct {
    struct wl_list link;
    struct wlr_input_popup_surface_v2 *popup;
    struct wlr_scene_tree *tree;
    struct wl_listener commit, destroy;
} Candidates;  /* 変換の候補の一覧 */

static struct wlr_input_method_manager_v2 *methods;
static struct wlr_text_input_manager_v3 *texts;
static struct wlr_input_method_v2 *im;
static struct wl_list inputs, popups;
static struct wl_listener new_method, new_text, focus_change, im_commit, im_popup, im_grab, im_destroy, grab_destroy;

/* 入力を受け付けている欄 */
static Text *active_text(void)
{
    Text *t;
    wl_list_for_each(t, &inputs, link)
        if (t->ti->focused_surface && t->ti->current_enabled) return t;
    return NULL;
}

bool ime_owns(struct wl_client *c)
{
    return im && wl_resource_get_client(im->resource) == c;
}

static struct wlr_input_method_keyboard_grab_v2 *grab(void)
{
    return im && im->active ? im->keyboard_grab : NULL;
}

bool ime_key(struct wlr_keyboard *kb, uint32_t time, uint32_t key, uint32_t state)
{
    struct wlr_input_method_keyboard_grab_v2 *g = grab();
    if (!g) return false;
    wlr_input_method_keyboard_grab_v2_set_keyboard(g, kb);
    wlr_input_method_keyboard_grab_v2_send_key(g, time, key, state);
    return true;
}

bool ime_modifiers(struct wlr_keyboard *kb, struct wlr_keyboard_modifiers *m)
{
    struct wlr_input_method_keyboard_grab_v2 *g = grab();
    if (!g) return false;
    wlr_input_method_keyboard_grab_v2_set_keyboard(g, kb);
    wlr_input_method_keyboard_grab_v2_send_modifiers(g, m);
    return true;
}

/* ---- 候補の一覧の位置 ---- */

/* カーソルのすぐ下に置く。画面に収まらなければ上に置く */
static void place(Candidates *c)
{
    const Text *t = active_text();
    int x, y;
    const bool show = t && c->popup->surface->mapped && sv_surface_at(t->ti->focused_surface, &x, &y);
    wlr_scene_node_set_enabled(&c->tree->node, show);
    if (!show) return;
    struct wlr_box cur = {0};
    if (t->ti->current.features & WLR_TEXT_INPUT_V3_FEATURE_CURSOR_RECTANGLE) cur = t->ti->current.cursor_rectangle;
    const int w = c->popup->surface->current.width, h = c->popup->surface->current.height;
    const Rect m = monitor_at(x + cur.x, y + cur.y);
    int px = x + cur.x, py = y + cur.y + cur.height;
    if (px + w > m.x + m.w) px = m.x + m.w - w;
    if (px < m.x) px = m.x;
    if (py + h > m.y + m.h) py = y + cur.y - h;
    if (py < m.y) py = m.y;
    wlr_scene_node_set_position(&c->tree->node, px, py);
    struct wlr_box rel = {x + cur.x - px, y + cur.y - py, cur.width, cur.height};
    wlr_input_popup_surface_v2_send_text_input_rectangle(c->popup, &rel);
}

void ime_moved(void)
{
    Candidates *c;
    wl_list_for_each(c, &popups, link) place(c);
}

static void on_popup_commit(struct wl_listener *l, void *data)
{
    (void)data;
    Candidates *c = wl_container_of(l, c, commit);
    place(c);
}

static void on_popup_destroy(struct wl_listener *l, void *data)
{
    (void)data;
    Candidates *c = wl_container_of(l, c, destroy);
    wl_list_remove(&c->commit.link);
    wl_list_remove(&c->destroy.link);
    wl_list_remove(&c->link);
    wlr_scene_node_destroy(&c->tree->node);
    free(c);
}

static void on_popup(struct wl_listener *l, void *data)
{
    (void)l;
    Candidates *c = calloc(1, sizeof *c);
    if (!c) return;
    c->popup = data;
    c->tree = wlr_scene_tree_create(sv.ime);
    wlr_scene_subsurface_tree_create(c->tree, c->popup->surface);
    LISTEN(&c->popup->surface->events.commit, &c->commit, on_popup_commit);
    LISTEN(&c->popup->events.destroy, &c->destroy, on_popup_destroy);
    wl_list_insert(&popups, &c->link);
    place(c);
}

/* ---- アプリから日本語入力へ ---- */

static void send_state(const struct wlr_text_input_v3 *t)
{
    if (t->active_features & WLR_TEXT_INPUT_V3_FEATURE_SURROUNDING_TEXT)
        wlr_input_method_v2_send_surrounding_text(im, t->current.surrounding.text ? t->current.surrounding.text : "",
                                                  t->current.surrounding.cursor, t->current.surrounding.anchor);
    wlr_input_method_v2_send_text_change_cause(im, t->current.text_change_cause);
    if (t->active_features & WLR_TEXT_INPUT_V3_FEATURE_CONTENT_TYPE)
        wlr_input_method_v2_send_content_type(im, t->current.content_type.hint, t->current.content_type.purpose);
    wlr_input_method_v2_send_done(im);
    ime_moved();
}

static void stop_input(void)
{
    if (!im) return;
    wlr_input_method_v2_send_deactivate(im);
    wlr_input_method_v2_send_done(im);
    ime_moved();
}

static void on_enable(struct wl_listener *l, void *data)
{
    (void)data;
    Text *t = wl_container_of(l, t, enable);
    if (!im || !t->ti->focused_surface) return;
    wlr_input_method_v2_send_activate(im);
    send_state(t->ti);
}

static void on_text_commit(struct wl_listener *l, void *data)
{
    (void)data;
    Text *t = wl_container_of(l, t, commit);
    if (im && t->ti->current_enabled) send_state(t->ti);
}

static void on_disable(struct wl_listener *l, void *data)
{
    (void)data;
    Text *t = wl_container_of(l, t, disable);
    if (t->ti->focused_surface) stop_input();
}

static void on_text_destroy(struct wl_listener *l, void *data)
{
    (void)data;
    Text *t = wl_container_of(l, t, destroy);
    const bool was = t->ti->current_enabled && t->ti->focused_surface;
    wl_list_remove(&t->enable.link);
    wl_list_remove(&t->commit.link);
    wl_list_remove(&t->disable.link);
    wl_list_remove(&t->destroy.link);
    wl_list_remove(&t->link);
    free(t);
    if (was) stop_input();
}

/* キー入力を受け取っているウィンドウに合わせる。日本語入力のプログラムがなければ、アプリは別の方法を使うので知らせない */
static void update_focus(void)
{
    struct wlr_surface *s = im ? sv.seat->keyboard_state.focused_surface : NULL;
    Text *t;
    wl_list_for_each(t, &inputs, link) {
        struct wlr_surface *old = t->ti->focused_surface;
        if (old && old != s) {
            const bool was = t->ti->current_enabled;
            wlr_text_input_v3_send_leave(t->ti);
            if (was) stop_input();
        }
    }
    wl_list_for_each(t, &inputs, link)
        if (s && !t->ti->focused_surface && wl_resource_get_client(t->ti->resource) == wl_resource_get_client(s->resource))
            wlr_text_input_v3_send_enter(t->ti, s);
}

static void on_focus_change(struct wl_listener *l, void *data)
{
    (void)l, (void)data;
    update_focus();
}

static void on_new_text(struct wl_listener *l, void *data)
{
    (void)l;
    Text *t = calloc(1, sizeof *t);
    if (!t) return;
    t->ti = data;
    LISTEN(&t->ti->events.enable, &t->enable, on_enable);
    LISTEN(&t->ti->events.commit, &t->commit, on_text_commit);
    LISTEN(&t->ti->events.disable, &t->disable, on_disable);
    LISTEN(&t->ti->events.destroy, &t->destroy, on_text_destroy);
    wl_list_insert(&inputs, &t->link);
    update_focus();
}

/* ---- 日本語入力からアプリへ ---- */

static void on_im_commit(struct wl_listener *l, void *data)
{
    (void)l, (void)data;
    const Text *t = active_text();
    if (!t) return;
    const struct wlr_input_method_v2_state *s = &im->current;
    if (s->preedit.text) wlr_text_input_v3_send_preedit_string(t->ti, s->preedit.text, s->preedit.cursor_begin, s->preedit.cursor_end);
    if (s->commit_text) wlr_text_input_v3_send_commit_string(t->ti, s->commit_text);
    if (s->delete.before_length || s->delete.after_length)
        wlr_text_input_v3_send_delete_surrounding_text(t->ti, s->delete.before_length, s->delete.after_length);
    wlr_text_input_v3_send_done(t->ti);
}

static void on_grab_destroy(struct wl_listener *l, void *data)
{
    (void)l;
    const struct wlr_input_method_keyboard_grab_v2 *g = data;
    UNLISTEN(&grab_destroy);
    if (g->keyboard) wlr_seat_keyboard_notify_modifiers(sv.seat, &g->keyboard->modifiers);  /* 渡していなかった分 */
}

static void on_im_grab(struct wl_listener *l, void *data)
{
    (void)l;
    struct wlr_input_method_keyboard_grab_v2 *g = data;
    struct wlr_keyboard *kb = wlr_seat_get_keyboard(sv.seat);
    if (kb) wlr_input_method_keyboard_grab_v2_set_keyboard(g, kb);
    wl_list_remove(&grab_destroy.link);
    LISTEN(&g->events.destroy, &grab_destroy, on_grab_destroy);
}

static void on_im_destroy(struct wl_listener *l, void *data)
{
    (void)l, (void)data;
    wl_list_remove(&im_commit.link);
    wl_list_remove(&im_popup.link);
    wl_list_remove(&im_grab.link);
    wl_list_remove(&im_destroy.link);
    im = NULL;
    update_focus();
}

static void on_new_method(struct wl_listener *l, void *data)
{
    (void)l;
    struct wlr_input_method_v2 *m = data;
    if (im) {  /* 使うのは 1 つだけ */
        wlr_input_method_v2_send_unavailable(m);
        return;
    }
    im = m;
    LISTEN(&im->events.commit, &im_commit, on_im_commit);
    LISTEN(&im->events.new_popup_surface, &im_popup, on_popup);
    LISTEN(&im->events.grab_keyboard, &im_grab, on_im_grab);
    LISTEN(&im->events.destroy, &im_destroy, on_im_destroy);
    update_focus();
}

void ime_start(void)
{
    wl_list_init(&inputs);
    wl_list_init(&popups);
    wl_list_init(&grab_destroy.link);
    methods = wlr_input_method_manager_v2_create(sv.display);
    LISTEN(&methods->events.input_method, &new_method, on_new_method);
    texts = wlr_text_input_manager_v3_create(sv.display);
    LISTEN(&texts->events.text_input, &new_text, on_new_text);
    LISTEN(&sv.seat->keyboard_state.events.focus_change, &focus_change, on_focus_change);
}

void ime_stop(void)
{
    wl_list_remove(&focus_change.link);
}
