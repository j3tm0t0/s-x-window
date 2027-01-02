/* キーボード、ポインター、タッチ。届いた操作は、いったん列に入れ、1 つずつ処理する。ウィンドウマネージャに渡したら、それを
   処理し終わるまで次に進まない。X の GrabModeSync と同じく、「前に出してから、同じクリックをアプリに渡す」ためと、
   続けて届いた操作が、メニューを開くなどした後の状態で扱われるようにするため */
#include "wl.h"
#include <X11/keysym.h>
#include <linux/input-event-codes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wlr/backend/libinput.h>
#include <wlr/backend/session.h>
#include <wlr/types/wlr_cursor_shape_v1.h>
#include <wlr/types/wlr_idle_inhibit_v1.h>
#include <wlr/types/wlr_idle_notify_v1.h>
#include <wlr/types/wlr_touch.h>
#include <wlr/types/wlr_virtual_keyboard_v1.h>
#include <wlr/types/wlr_virtual_pointer_v1.h>
#include <wlr/types/wlr_xcursor_manager.h>

#define REPEAT_DELAY 600
#define REPEAT_RATE 25

typedef struct {
    struct wl_list link;
    struct wlr_keyboard *kb;
    struct wl_client *client;         /* 仮想キーボードを作ったプログラム */
    struct wl_listener key, modifiers, destroy;
} Keyboard;

typedef struct {
    struct wl_list link;
    struct wlr_input_device *dev;
    struct wl_listener destroy;
} Pointer;

typedef struct {
    enum { MOTION, BUTTON, AXIS, FRAME, KEY, MODIFIERS, REPEAT } type;
    uint32_t time;
    double x, y;
    uint32_t code;                    /* ボタンかキー */
    bool down;
    unsigned int state;               /* 押す前の修飾キー */
    Keyboard *from;
    struct wlr_keyboard_modifiers mods;
    struct wlr_pointer_axis_event axis;
} Input;

static Input *queue;
static int nqueue, room;
static struct wl_list keyboards, pointers;
static struct wlr_idle_notifier_v1 *idle;
static struct wlr_xcursor_manager *shapes;
static struct wlr_virtual_keyboard_manager_v1 *virtual_keyboards;
static struct wlr_virtual_pointer_manager_v1 *virtual_pointers;
static struct wlr_cursor_shape_manager_v1 *shape_manager;
static struct xkb_keymap *keymap;
static struct wl_event_source *repeat;

static double px, py;                 /* 処理の済んだポインターの位置。画面の矢印は先に動いている */
static unsigned int buttons;          /* 押されているボタン。X の Button1Mask など */
static unsigned int mods_now;
static uint32_t to_app[8];            /* アプリに渡したボタン。離したことも必ず渡す */
static int nto_app;
static Window implicit;               /* ウィンドウマネージャが受け取ったボタンを離すまで、続きも渡す */
static Window hover_id;              /* ポインターの下にある、ウィンドウマネージャのウィンドウ */
static Input frozen;                  /* ウィンドウマネージャの返事を待っている、アプリの上のクリック */
static bool is_frozen;
static double wheel;                  /* なめらかなスクロールの端数 */

static uint32_t app_keys[32];         /* アプリに渡したキー */
static int napp_keys;
static KeyCode passive;               /* XGrabKey で受け取ったキー。離すまでは、ほかのキーも受け取る */
static KeyCode held;                  /* 繰り返しているキー */

static void push(Input i)
{
    /* 消えている画面を点けた操作は、そこで捨てる。見えないまま、ロックのパスワードなどに入力しないようにする */
    const bool press = (i.type == KEY || i.type == BUTTON) && i.down;
    if ((press || i.type == AXIS || i.type == MOTION) && sv_wake(i.type == MOTION) && i.type != MOTION) {
        wlr_idle_notifier_v1_notify_activity(idle, sv.seat);
        return;
    }
    if (nqueue == room) {
        Input *p = realloc(queue, (room ? room * 2 : 64) * sizeof *p);
        if (!p) return;
        queue = p;
        room = room ? room * 2 : 64;
    }
    queue[nqueue++] = i;
    if (i.type != REPEAT) wlr_idle_notifier_v1_notify_activity(idle, sv.seat);
}

struct xkb_keymap *input_keymap(void) { return keymap; }

void input_query(int *x, int *y, unsigned int *mask)
{
    *x = (int)px, *y = (int)py;
    *mask = mods_now | buttons;
}

unsigned int input_button(void)
{
    return buttons & Button1Mask || !buttons ? Button1 : buttons & Button2Mask ? Button2 : Button3;
}

/* ---- ポインターの下にあるもの ---- */

typedef struct {
    struct wlr_surface *surface;      /* アプリかパネルの絵。なければ NULL */
    double sx, sy;
    XWin *win;                        /* それを含むウィンドウ。なければ背景 */
} Hit;

static Hit at(double x, double y)
{
    Hit h = {0};
    struct wlr_scene_tree *from = sv.locked ? sv.lock : &sv.scene->tree;
    struct wlr_scene_node *n = wlr_scene_node_at(&from->node, x, y, &h.sx, &h.sy);
    if (!n) return h;
    if (n->type == WLR_SCENE_NODE_BUFFER) {
        const struct wlr_scene_surface *s = wlr_scene_surface_try_from_buffer(wlr_scene_buffer_from_node(n));
        if (s) h.surface = s->surface;
    }
    for (struct wlr_scene_tree *t = n->parent; t && !h.win; t = t->node.parent)
        h.win = t == sv.stack ? NULL : t->node.data;
    return h;
}

static void post_button(bool down, unsigned int button, XWin *w, Window sub)
{
    int ox = 0, oy = 0;
    if (w) x_origin(w, &ox, &oy);
    x_post((XEvent){.xbutton = {.type = down ? ButtonPress : ButtonRelease, .window = w ? w->id : DefaultRootWindow(dpy),
                                .root = DefaultRootWindow(dpy), .subwindow = sub, .time = x_now(), .button = button,
                                .x = (int)px - ox, .y = (int)py - oy, .x_root = (int)px, .y_root = (int)py,
                                .state = mods_now | buttons, .same_screen = True}});
}

static void send_enter(Hit h, uint32_t time)
{
    wlr_seat_pointer_notify_enter(sv.seat, h.surface, h.sx, h.sy);
    wlr_seat_pointer_notify_motion(sv.seat, time, h.sx, h.sy);
}

static void set_hover(XWin *w)
{
    const Window id = w ? w->id : None;
    if (id == hover_id) return;
    XWin *old = hover_id ? x_find(hover_id) : NULL;
    if (old && old->mask & LeaveWindowMask)
        x_post((XEvent){.xcrossing = {.type = LeaveNotify, .window = old->id, .mode = NotifyNormal, .time = x_now()}});

    hover_id = id;
}

static void point(uint32_t time)
{
    const Hit h = at(px, py);
    if (!sv.locked) set_hover(h.win);
    if (h.surface) {
        if (sv.seat->pointer_state.focused_surface != h.surface) sv_show_arrow();  /* アプリが形を決めるまで */
        send_enter(h, time);
        return;
    }
    if (sv.seat->pointer_state.focused_surface) wlr_seat_pointer_notify_clear_focus(sv.seat);
    sv_show_arrow();
}

static bool wm_has_pointer(void)
{
    return !sv.locked && (xs.pointer || implicit);
}

/* ウィンドウの位置や重なりが変わって、ポインターの下のものが替わったかもしれない */
void input_rebase(void)
{
    if (wm_has_pointer() || is_frozen || nto_app) return;
    point(x_now());
}

void input_grab_changed(void)
{
    if (xs.pointer) {
        if (sv.seat->pointer_state.focused_surface) wlr_seat_pointer_notify_clear_focus(sv.seat);
        sv_show_arrow();
    } else {
        implicit = None;
        sv.dirty = true;
    }
}

static void do_motion(const Input *i)
{
    const double ox = px, oy = py;
    px = i->x, py = i->y;
    if (wm_has_pointer()) {
        x_post((XEvent){.xmotion = {.type = MotionNotify, .window = DefaultRootWindow(dpy), .root = DefaultRootWindow(dpy),
                                    .time = x_now(), .x = (int)px, .y = (int)py, .x_root = (int)px, .y_root = (int)py,
                                    .state = mods_now | buttons, .same_screen = True}});
        return;
    }
    if (nto_app && !sv.seat->drag && sv.seat->pointer_state.focused_surface) {  /* 押したまま外に出ても、同じアプリに届ける */
        struct wlr_seat_pointer_state *p = &sv.seat->pointer_state;
        wlr_seat_pointer_notify_motion(sv.seat, i->time, p->sx + px - ox, p->sy + py - oy);
        return;
    }
    point(i->time);
}

static unsigned int x_button(uint32_t code)
{
    switch (code) {
    case BTN_LEFT: return Button1;
    case BTN_MIDDLE: return Button2;
    case BTN_RIGHT: return Button3;
    case BTN_SIDE: return 8;
    case BTN_EXTRA: return 9;
    }
    return 10;
}

static void button_to_app(const Input *i)
{
    const Hit h = at(px, py);
    if (h.surface) {
        send_enter(h, i->time);
        if (!h.win && !sv.locked) sv_layer_clicked(h.surface);
    }
    wlr_seat_pointer_notify_button(sv.seat, i->time, i->code, WL_POINTER_BUTTON_STATE_PRESSED);
    wlr_seat_pointer_notify_frame(sv.seat);
    if (nto_app < (int)(sizeof to_app / sizeof *to_app)) to_app[nto_app++] = i->code;
}

static void do_button(const Input *i)
{
    const unsigned int b = x_button(i->code), bit = b <= 5 ? Button1Mask << (b - 1) : 0;
    if (!i->down) {
        bool app = false;
        for (int k = 0; k < nto_app; k++)
            if (to_app[k] == i->code) {
                to_app[k] = to_app[--nto_app];
                app = true;
                break;
            }
        if (app) {
            wlr_seat_pointer_notify_button(sv.seat, i->time, i->code, WL_POINTER_BUTTON_STATE_RELEASED);
            wlr_seat_pointer_notify_frame(sv.seat);
        }
        if (wm_has_pointer()) post_button(false, b, NULL, None);
        buttons &= ~bit;
        if (!buttons) implicit = None;
        if (!nto_app && !wm_has_pointer()) sv.dirty = true;
        return;
    }
    if (sv.locked) {
        button_to_app(i);
        return;
    }
    if (wm_has_pointer()) {
        post_button(true, b, xs.pointer ? NULL : x_find(implicit), None);
        buttons |= bit;
        return;
    }
    if (nto_app) {
        buttons |= bit;
        button_to_app(i);
        return;
    }
    const Hit h = at(px, py);
    if (h.win && h.win->view) {
        XWin *frame = h.win->parent;
        if (frame && frame->button_grab) {
            frozen = *i;
            is_frozen = true;
            implicit = frame->id;
            post_button(true, b, frame, h.win->id);
        } else {
            button_to_app(i);
        }
    } else if (h.surface) {
        button_to_app(i);
    } else {
        if (wlr_seat_pointer_has_grab(sv.seat)) wlr_seat_pointer_end_grab(sv.seat);  /* アプリが開いているメニューを閉じる */
        implicit = h.win ? h.win->id : DefaultRootWindow(dpy);
        post_button(true, b, h.win, None);
    }
    buttons |= bit;
}

static void axis_to_app(const struct wlr_pointer_axis_event *a)
{
    const Hit h = at(px, py);
    if (!h.surface) return;
    send_enter(h, a->time_msec);
    wlr_seat_pointer_notify_axis(sv.seat, a->time_msec, a->orientation, a->delta, a->delta_discrete, a->source,
                                 a->relative_direction);
    wlr_seat_pointer_notify_frame(sv.seat);
}

static void do_axis(const Input *i)
{
    const struct wlr_pointer_axis_event *a = &i->axis;
    if (sv.locked) {
        axis_to_app(a);
        return;
    }
    const unsigned int up = a->orientation == WL_POINTER_AXIS_VERTICAL_SCROLL ? Button4 : 6;
    if (wm_has_pointer()) {  /* 開いているメニューを送る */
        wheel += a->delta_discrete ? a->delta_discrete / 120.0 : a->delta / 15;
        for (; wheel >= 1; wheel--) post_button(true, up + 1, NULL, None), post_button(false, up + 1, NULL, None);
        for (; wheel <= -1; wheel++) post_button(true, up, NULL, None), post_button(false, up, NULL, None);
        return;
    }
    wheel = 0;
    const Hit h = at(px, py);
    XWin *frame = h.win && h.win->view ? h.win->parent : NULL;
    if (frame && frame->button_grab) {
        frozen = *i;
        is_frozen = true;
        post_button(true, a->delta > 0 ? up + 1 : up, frame, h.win->id);
    } else {
        axis_to_app(a);
    }
}

/* XAllowEvents。replay なら、止めていた操作をアプリに渡す */
void input_allow(bool replay)
{
    if (!is_frozen) return;
    is_frozen = false;
    if (!replay) return;
    if (frozen.type == AXIS) {
        axis_to_app(&frozen.axis);
        return;
    }
    implicit = None;
    button_to_app(&frozen);
}

/* ---- キーボード ---- */

static bool wm_has_keys(void)
{
    return !sv.locked && (xs.keyboard || passive);
}

static void post_key(bool down, KeyCode k, unsigned int state, Time t)
{
    x_post((XEvent){.xkey = {.type = down ? KeyPress : KeyRelease, .window = DefaultRootWindow(dpy), .root = DefaultRootWindow(dpy),
                             .time = t, .keycode = k, .state = state | buttons, .x = (int)px, .y = (int)py,
                             .x_root = (int)px, .y_root = (int)py, .same_screen = True}});
}

static void stop_repeat(void)
{
    held = 0;
    if (repeat) wl_event_source_timer_update(repeat, 0);
}

static int on_repeat(void *data)
{
    (void)data;
    if (held) push((Input){.type = REPEAT, .code = held});
    return 0;
}

static void key_to_app(const Input *i)
{
    const bool ime = i->from->client && ime_owns(i->from->client);
    if (!sv.locked && !ime && ime_key(i->from->kb, i->time, i->code, i->down)) return;
    wlr_seat_set_keyboard(sv.seat, i->from->kb);
    wlr_seat_keyboard_notify_key(sv.seat, i->time, i->code, i->down);
}

static void do_key(const Input *i)
{
    const KeyCode k = i->code + 8;
    const bool ime = i->from->client && ime_owns(i->from->client);  /* 日本語入力が戻してきたキー */
    /* キー配列の違う仮想キーボードのキーは、番号の意味が違うので、割り当てとは比べない */
    const bool ours = !ime && wlr_keyboard_keymaps_match(i->from->kb->keymap, keymap);
    if (i->down) {
        /* ロックしている間も、スリープできないパソコンの電源ボタンでは、また画面を消す */
        if (ours && sv.locked && xkb_state_key_get_one_sym(i->from->kb->xkb_state, k) == XKB_KEY_XF86PowerOff &&
            x_key_grabbed(k, i->state) && !power_can_suspend()) {
            wayland_blank();
            return;
        }
        if (ours && !sv.locked && (wm_has_keys() || x_key_grabbed(k, i->state))) {
            if (!wm_has_keys()) passive = k;
            post_key(true, k, i->state, x_now());
            stop_repeat();
            if (xkb_keymap_key_repeats(keymap, k)) {
                held = k;
                wl_event_source_timer_update(repeat, REPEAT_DELAY);
            }
            return;
        }
        if (!ime && napp_keys < (int)(sizeof app_keys / sizeof *app_keys)) app_keys[napp_keys++] = i->code;
        key_to_app(i);
        return;
    }
    if (k == held) stop_repeat();
    bool app = ime;
    for (int n = 0; n < napp_keys && !ime; n++)
        if (app_keys[n] == i->code) {
            app_keys[n] = app_keys[--napp_keys];
            app = true;
            break;
        }
    if (app) key_to_app(i);  /* 押したことを渡したキーは、離したことも渡す */
    if (ours && wm_has_keys()) post_key(false, k, i->state, x_now());
    if (k == passive) passive = 0;
}

static void do_modifiers(const Input *i)
{
    struct wlr_keyboard *kb = i->from->kb;
    struct wlr_keyboard_modifiers m = i->mods;
    const bool ime = i->from->client && ime_owns(i->from->client);
    if (!ime) mods_now = (m.depressed | m.latched | m.locked) & 0xff;
    if (!sv.locked && !ime && ime_modifiers(kb, &m)) return;
    wlr_seat_set_keyboard(sv.seat, kb);
    wlr_seat_keyboard_notify_modifiers(sv.seat, &m);
}

/* 押し続けたキー。X と同じく、離したのと同じ時刻にまた押したことにする */
static void do_repeat(const Input *i)
{
    if (!held || i->code != held) return;
    if (!wm_has_keys()) {
        stop_repeat();
        return;
    }
    const Time t = x_now();
    post_key(false, held, mods_now, t);
    post_key(true, held, mods_now, t);
    wl_event_source_timer_update(repeat, 1000 / REPEAT_RATE);
}

/* s にキー入力を移す。NULL なら、どこにも渡さない */
void input_focus(struct wlr_surface *s)
{
    struct wlr_keyboard *kb = wlr_seat_get_keyboard(sv.seat);
    if (!s) wlr_seat_keyboard_notify_clear_focus(sv.seat);
    else if (sv.seat->keyboard_state.focused_surface != s)
        wlr_seat_keyboard_notify_enter(sv.seat, s, app_keys, napp_keys, kb ? &kb->modifiers : NULL);
}

void input_step(void)
{
    /* 返事がないまま次に進むのは、ウィンドウマネージャがクリックを別のことに使ったとき。アプリには渡さない */
    if (!x_events()) is_frozen = false;
    while (nqueue && !x_events()) {
        const Input i = queue[0];
        memmove(queue, queue + 1, --nqueue * sizeof *queue);
        switch (i.type) {
        case MOTION: do_motion(&i); break;
        case BUTTON: do_button(&i); break;
        case AXIS: do_axis(&i); break;
        case FRAME: wlr_seat_pointer_notify_frame(sv.seat); break;
        case KEY: do_key(&i); break;
        case MODIFIERS: do_modifiers(&i); break;
        case REPEAT: do_repeat(&i); break;
        }
    }
}

/* ---- 機器 ---- */

/* 画面の切り替え (Ctrl+Alt+F1 など) は、すぐに処理する */
static bool switch_vt(struct wlr_keyboard *kb, uint32_t code)
{
    const xkb_keysym_t *s;
    const int n = sv.session ? xkb_state_key_get_syms(kb->xkb_state, code + 8, &s) : 0;
    for (int i = 0; i < n; i++)
        if (s[i] >= XKB_KEY_XF86Switch_VT_1 && s[i] <= XKB_KEY_XF86Switch_VT_12) {
            wlr_session_change_vt(sv.session, s[i] - XKB_KEY_XF86Switch_VT_1 + 1);
            return true;
        }
    return false;
}

static void on_key(struct wl_listener *l, void *data)
{
    Keyboard *k = wl_container_of(l, k, key);
    const struct wlr_keyboard_key_event *e = data;
    if (!k->kb->keymap) return;
    const bool down = e->state == WL_KEYBOARD_KEY_STATE_PRESSED;
    if (down && !k->client && switch_vt(k->kb, e->keycode)) return;
    const struct wlr_keyboard_modifiers *m = &k->kb->modifiers;
    push((Input){.type = KEY, .time = e->time_msec, .code = e->keycode, .down = down, .from = k,
                 .state = (m->depressed | m->latched | m->locked) & 0xff});
}

static void on_modifiers(struct wl_listener *l, void *data)
{
    (void)data;
    Keyboard *k = wl_container_of(l, k, modifiers);
    push((Input){.type = MODIFIERS, .from = k, .mods = k->kb->modifiers});
}

static void on_keyboard_gone(struct wl_listener *l, void *data)
{
    (void)data;
    Keyboard *k = wl_container_of(l, k, destroy);
    int n = 0;
    for (int i = 0; i < nqueue; i++)
        if (queue[i].from != k) queue[n++] = queue[i];
    nqueue = n;
    wl_list_remove(&k->key.link);
    wl_list_remove(&k->modifiers.link);
    wl_list_remove(&k->destroy.link);
    wl_list_remove(&k->link);
    free(k);
}

static void add_keyboard(struct wlr_keyboard *kb, struct wl_client *client)
{
    Keyboard *k = calloc(1, sizeof *k);
    if (!k) return;
    k->kb = kb;
    k->client = client;
    if (!client) wlr_keyboard_set_keymap(kb, keymap);  /* 仮想キーボードは、自分のキー配列を送ってくる */
    wlr_keyboard_set_repeat_info(kb, REPEAT_RATE, REPEAT_DELAY);
    LISTEN(&kb->events.key, &k->key, on_key);
    LISTEN(&kb->events.modifiers, &k->modifiers, on_modifiers);
    LISTEN(&kb->base.events.destroy, &k->destroy, on_keyboard_gone);
    wl_list_insert(&keyboards, &k->link);
    if (!client) wlr_seat_set_keyboard(sv.seat, kb);
}

static void on_pointer_gone(struct wl_listener *l, void *data)
{
    (void)data;
    Pointer *p = wl_container_of(l, p, destroy);
    wlr_cursor_detach_input_device(sv.cursor, p->dev);
    wl_list_remove(&p->destroy.link);
    wl_list_remove(&p->link);
    free(p);
}

static void add_pointer(struct wlr_input_device *dev)
{
    Pointer *p = calloc(1, sizeof *p);
    if (!p) return;
    p->dev = dev;
    if (wlr_input_device_is_libinput(dev)) {
        struct libinput_device *d = wlr_libinput_get_device_handle(dev);
        if (libinput_device_config_tap_get_finger_count(d) > 0)
            libinput_device_config_tap_set_enabled(d, LIBINPUT_CONFIG_TAP_ENABLED);
    }
    wlr_cursor_attach_input_device(sv.cursor, dev);
    LISTEN(&dev->events.destroy, &p->destroy, on_pointer_gone);
    wl_list_insert(&pointers, &p->link);
}

static struct wl_listener new_input, new_virtual_keyboard, new_virtual_pointer;

static void on_new_input(struct wl_listener *l, void *data)
{
    (void)l;
    struct wlr_input_device *dev = data;
    switch (dev->type) {
    case WLR_INPUT_DEVICE_KEYBOARD: add_keyboard(wlr_keyboard_from_input_device(dev), NULL); break;
    case WLR_INPUT_DEVICE_POINTER: case WLR_INPUT_DEVICE_TOUCH: add_pointer(dev); break;
    default: break;
    }
}

static void on_new_virtual_keyboard(struct wl_listener *l, void *data)
{
    (void)l;
    struct wlr_virtual_keyboard_v1 *v = data;
    add_keyboard(&v->keyboard, wl_resource_get_client(v->resource));
}

static void on_new_virtual_pointer(struct wl_listener *l, void *data)
{
    (void)l;
    const struct wlr_virtual_pointer_v1_new_pointer_event *e = data;
    add_pointer(&e->new_pointer->pointer.base);
}

/* ---- 動画の再生中などに、画面を消さない ---- */

static struct wlr_idle_inhibit_manager_v1 *inhibit;
static struct wl_listener new_inhibitor;

void input_check_idle(void)
{
    static bool was;
    bool on = false;
    struct wlr_idle_inhibitor_v1 *i;
    int x, y;
    wl_list_for_each(i, &inhibit->inhibitors, link) if (sv_surface_at(i->surface, &x, &y)) on = true;  /* 見えているものだけ */
    if (on != was) wlr_idle_notifier_v1_set_inhibited(idle, on);
    was = on;
}

static void on_new_inhibitor(struct wl_listener *l, void *data) { (void)l, (void)data; sv.dirty = true; }

/* ---- 矢印 ---- */

static struct wl_listener motion, motion_absolute, button, axis, frame, touch_down, touch_up, touch_motion;

static void moved(uint32_t time)
{
    push((Input){.type = MOTION, .time = time, .x = sv.cursor->x, .y = sv.cursor->y});
}

static void on_motion(struct wl_listener *l, void *data)
{
    (void)l;
    const struct wlr_pointer_motion_event *e = data;
    wlr_cursor_move(sv.cursor, &e->pointer->base, e->delta_x, e->delta_y);
    moved(e->time_msec);
}

static void on_motion_absolute(struct wl_listener *l, void *data)
{
    (void)l;
    const struct wlr_pointer_motion_absolute_event *e = data;
    wlr_cursor_warp_absolute(sv.cursor, &e->pointer->base, e->x, e->y);
    moved(e->time_msec);
}

static void on_button(struct wl_listener *l, void *data)
{
    (void)l;
    const struct wlr_pointer_button_event *e = data;
    push((Input){.type = BUTTON, .time = e->time_msec, .code = e->button, .down = e->state == WL_POINTER_BUTTON_STATE_PRESSED});
}

static void on_axis(struct wl_listener *l, void *data)
{
    (void)l;
    const struct wlr_pointer_axis_event *e = data;
    push((Input){.type = AXIS, .time = e->time_msec, .axis = *e});
}

static void on_frame(struct wl_listener *l, void *data)
{
    (void)l, (void)data;
    push((Input){.type = FRAME});
}

/* タッチは、X と同じく、1 本目の指を左ボタンとして扱う */
static int32_t finger = -1;

static void on_touch_down(struct wl_listener *l, void *data)
{
    (void)l;
    const struct wlr_touch_down_event *e = data;
    if (finger >= 0) return;
    finger = e->touch_id;
    wlr_cursor_warp_absolute(sv.cursor, &e->touch->base, e->x, e->y);
    moved(e->time_msec);
    push((Input){.type = BUTTON, .time = e->time_msec, .code = BTN_LEFT, .down = true});
}

static void on_touch_up(struct wl_listener *l, void *data)
{
    (void)l;
    const struct wlr_touch_up_event *e = data;
    if (e->touch_id != finger) return;
    finger = -1;
    push((Input){.type = BUTTON, .time = e->time_msec, .code = BTN_LEFT, .down = false});
}

static void on_touch_motion(struct wl_listener *l, void *data)
{
    (void)l;
    const struct wlr_touch_motion_event *e = data;
    if (e->touch_id != finger) return;
    wlr_cursor_warp_absolute(sv.cursor, &e->touch->base, e->x, e->y);
    moved(e->time_msec);
}

static struct wl_listener set_cursor, set_shape;

static void on_set_cursor(struct wl_listener *l, void *data)
{
    (void)l;
    const struct wlr_seat_pointer_request_set_cursor_event *e = data;
    if (e->seat_client == sv.seat->pointer_state.focused_client && !wm_has_pointer())
        wlr_cursor_set_surface(sv.cursor, e->surface, e->hotspot_x, e->hotspot_y);
}

static void on_set_shape(struct wl_listener *l, void *data)
{
    (void)l;
    const struct wlr_cursor_shape_manager_v1_request_set_shape_event *e = data;
    if (e->device_type != WLR_CURSOR_SHAPE_MANAGER_V1_DEVICE_TYPE_POINTER || wm_has_pointer() ||
        e->seat_client != sv.seat->pointer_state.focused_client)
        return;
    if (e->shape == WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT) sv_show_arrow();
    else wlr_cursor_set_xcursor(sv.cursor, shapes, wlr_cursor_shape_v1_name(e->shape));
}

/* ---- 開始 ---- */

/* キー配列。環境変数 XKB_DEFAULT_LAYOUT などがなければ、Debian と Ubuntu の /etc/default/keyboard に従う */
static struct xkb_keymap *make_keymap(void)
{
    struct xkb_context *c = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    if (!c) return NULL;
    static const char *const key[] = {"XKBMODEL=", "XKBLAYOUT=", "XKBVARIANT=", "XKBOPTIONS="};
    char v[4][256] = {"", "", "", ""}, line[512];
    FILE *f = getenv("XKB_DEFAULT_LAYOUT") || getenv("XKB_DEFAULT_OPTIONS") ? NULL : fopen("/etc/default/keyboard", "re");
    while (f && fgets(line, sizeof line, f))
        for (int i = 0; i < 4; i++) {
            const size_t n = strlen(key[i]);
            if (strncmp(line, key[i], n)) continue;
            const char *s = line + n + strspn(line + n, "\"'");
            snprintf(v[i], sizeof v[i], "%.*s", (int)strcspn(s, "\"'\r\n"), s);
        }
    if (f) fclose(f);
    const struct xkb_rule_names names = {.model = *v[0] ? v[0] : NULL, .layout = *v[1] ? v[1] : NULL,
                                         .variant = *v[2] ? v[2] : NULL, .options = *v[3] ? v[3] : NULL};
    struct xkb_keymap *m = xkb_keymap_new_from_names(c, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
    if (!m) {
        fputs("s-x-window: キー配列の指定が読めないので、既定のものを使う\n", stderr);
        m = xkb_keymap_new_from_names(c, &(struct xkb_rule_names){.layout = "us"}, XKB_KEYMAP_COMPILE_NO_FLAGS);
    }
    xkb_context_unref(c);
    return m;
}

void input_start(struct wlr_backend *b)
{
    wl_list_init(&keyboards);
    wl_list_init(&pointers);
    if (!(keymap = make_keymap())) exit(1);
    repeat = wl_event_loop_add_timer(sv.loop, on_repeat, NULL);
    idle = wlr_idle_notifier_v1_create(sv.display);
    inhibit = wlr_idle_inhibit_v1_create(sv.display);
    LISTEN(&inhibit->events.new_inhibitor, &new_inhibitor, on_new_inhibitor);
    shapes = wlr_xcursor_manager_create(getenv("XCURSOR_THEME"), getenv("XCURSOR_SIZE") ? atoi(getenv("XCURSOR_SIZE")) : 24);
    LISTEN(&b->events.new_input, &new_input, on_new_input);
    virtual_keyboards = wlr_virtual_keyboard_manager_v1_create(sv.display);
    LISTEN(&virtual_keyboards->events.new_virtual_keyboard, &new_virtual_keyboard, on_new_virtual_keyboard);
    virtual_pointers = wlr_virtual_pointer_manager_v1_create(sv.display);
    LISTEN(&virtual_pointers->events.new_virtual_pointer, &new_virtual_pointer, on_new_virtual_pointer);
    LISTEN(&sv.cursor->events.motion, &motion, on_motion);
    LISTEN(&sv.cursor->events.motion_absolute, &motion_absolute, on_motion_absolute);
    LISTEN(&sv.cursor->events.button, &button, on_button);
    LISTEN(&sv.cursor->events.axis, &axis, on_axis);
    LISTEN(&sv.cursor->events.frame, &frame, on_frame);
    LISTEN(&sv.cursor->events.touch_down, &touch_down, on_touch_down);
    LISTEN(&sv.cursor->events.touch_up, &touch_up, on_touch_up);
    LISTEN(&sv.cursor->events.touch_motion, &touch_motion, on_touch_motion);
    LISTEN(&sv.seat->events.request_set_cursor, &set_cursor, on_set_cursor);
    shape_manager = wlr_cursor_shape_manager_v1_create(sv.display, 1);
    LISTEN(&shape_manager->events.request_set_shape, &set_shape, on_set_shape);
    wlr_seat_set_capabilities(sv.seat, WL_SEAT_CAPABILITY_POINTER | WL_SEAT_CAPABILITY_KEYBOARD);
}

void input_stop(void)
{
    wl_list_remove(&new_input.link);
}
