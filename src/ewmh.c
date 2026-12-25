/* EWMH (ウィンドウマネージャとアプリの間の通信仕様)。対応した項目だけを _NET_SUPPORTED に載せる */
#include "sxw.h"
#include <X11/Xatom.h>
#include <stdlib.h>
#include <string.h>

static Window check;

static void set_root(Atom prop, Atom type, const long *v, int n)
{
    XChangeProperty(dpy, root, prop, type, 32, PropModeReplace, (const unsigned char *)v, n);
}

static long *before;  /* 前のウィンドウマネージャが残した、開いた順の一覧 */
static unsigned long nbefore;

void ewmh_init(Window w)
{
    check = w;
    before = get_prop(root, _NET_CLIENT_LIST, XA_WINDOW, &nbefore);
    const long id = w;
    XChangeProperty(dpy, w, _NET_SUPPORTING_WM_CHECK, XA_WINDOW, 32, PropModeReplace, (unsigned char *)&id, 1);
    XChangeProperty(dpy, w, _NET_WM_NAME, UTF8_STRING, 8, PropModeReplace, (unsigned char *)"s-x-window", 10);
    set_root(_NET_SUPPORTING_WM_CHECK, XA_WINDOW, &id, 1);
    const long atoms[] = {
        _NET_SUPPORTED, _NET_SUPPORTING_WM_CHECK, _NET_CLIENT_LIST, _NET_CLIENT_LIST_STACKING, _NET_ACTIVE_WINDOW,
        _NET_NUMBER_OF_DESKTOPS, _NET_CURRENT_DESKTOP, _NET_DESKTOP_GEOMETRY, _NET_DESKTOP_VIEWPORT, _NET_WORKAREA,
        _NET_CLOSE_WINDOW, _NET_REQUEST_FRAME_EXTENTS, _NET_FRAME_EXTENTS, _NET_WM_MOVERESIZE, _NET_WM_NAME,
        _NET_WM_STRUT, _NET_WM_STRUT_PARTIAL, _NET_WM_USER_TIME, _NET_WM_USER_TIME_WINDOW, _NET_WM_ALLOWED_ACTIONS,
        _NET_WM_ACTION_MOVE, _NET_WM_ACTION_RESIZE, _NET_WM_ACTION_MAXIMIZE_HORZ, _NET_WM_ACTION_MAXIMIZE_VERT,
        _NET_WM_ACTION_FULLSCREEN, _NET_WM_ACTION_CLOSE,
        _NET_WM_STATE, _NET_WM_STATE_MODAL, _NET_WM_STATE_FULLSCREEN, _NET_WM_STATE_MAXIMIZED_VERT,
        _NET_WM_STATE_MAXIMIZED_HORZ, _NET_WM_STATE_FOCUSED, _NET_WM_STATE_HIDDEN, _NET_WM_ACTION_MINIMIZE,
        _NET_WM_DESKTOP, _NET_WM_ACTION_CHANGE_DESKTOP,
        _NET_WM_WINDOW_TYPE, _NET_WM_WINDOW_TYPE_NORMAL, _NET_WM_WINDOW_TYPE_UTILITY, _NET_WM_WINDOW_TYPE_TOOLBAR,
        _NET_WM_WINDOW_TYPE_MENU, _NET_WM_WINDOW_TYPE_DIALOG, _NET_WM_WINDOW_TYPE_DOCK, _NET_WM_WINDOW_TYPE_DESKTOP,
        _NET_WM_WINDOW_TYPE_SPLASH, _NET_WM_WINDOW_TYPE_NOTIFICATION,
    };
    set_root(_NET_SUPPORTED, XA_ATOM, atoms, sizeof atoms / sizeof *atoms);
    const long desks = DESKS, zero[2 * DESKS] = {0};
    unsigned long n;
    long *now = get_prop(root, _NET_CURRENT_DESKTOP, XA_CARDINAL, &n);  /* 前のウィンドウマネージャが残した番号 */
    if (now && now[0] >= 0 && now[0] < DESKS) desk_now = now[0];
    if (now) XFree(now);
    set_root(_NET_NUMBER_OF_DESKTOPS, XA_CARDINAL, &desks, 1);
    ewmh_desk();
    set_root(_NET_DESKTOP_VIEWPORT, XA_CARDINAL, zero, 2 * DESKS);
    ewmh_geometry();
    ewmh_lists();
    ewmh_active();
}

/* 再起動するときは、開いた順を引き継ぐために、一覧を残す。いまの画面の番号は、次のウィンドウマネージャのために
   いつも残す (ウィンドウに付けた番号も残るので、ずれないようにする) */
void ewmh_tini(bool restarting)
{
    const Atom props[] = {_NET_SUPPORTING_WM_CHECK, _NET_SUPPORTED, _NET_CLIENT_LIST, _NET_CLIENT_LIST_STACKING,
                          _NET_ACTIVE_WINDOW, _NET_NUMBER_OF_DESKTOPS, _NET_DESKTOP_GEOMETRY,
                          _NET_DESKTOP_VIEWPORT, _NET_WORKAREA};
    for (size_t i = 0; i < sizeof props / sizeof *props; i++)
        if (!restarting || props[i] != _NET_CLIENT_LIST) XDeleteProperty(dpy, root, props[i]);
}

/* 画面の大きさと、パネルを除いた領域 */
void ewmh_geometry(void)
{
    Rect all = {0, 0, screen_w, screen_h}, w = work_area(all);
    const long size[2] = {all.w, all.h};
    long area[4 * DESKS];
    for (int i = 0; i < DESKS; i++) area[4 * i] = w.x, area[4 * i + 1] = w.y, area[4 * i + 2] = w.w, area[4 * i + 3] = w.h;
    set_root(_NET_DESKTOP_GEOMETRY, XA_CARDINAL, size, 2);
    set_root(_NET_WORKAREA, XA_CARDINAL, area, 4 * DESKS);
}

void ewmh_desk(void)
{
    const long now = desk_now;
    set_root(_NET_CURRENT_DESKTOP, XA_CARDINAL, &now, 1);
}

#define ALL_DESKS 0xffffffffL

void ewmh_client_desk(const Client *c)
{
    const long v = c->desk < 0 ? ALL_DESKS : c->desk;
    XChangeProperty(dpy, c->win, _NET_WM_DESKTOP, XA_CARDINAL, 32, PropModeReplace, (const unsigned char *)&v, 1);
}

/* 0xffffffff はどの画面にも出す。ない番号なら otherwise */
static int desk_of(long v, int otherwise)
{
    if ((v & ALL_DESKS) == ALL_DESKS) return -1;
    return v >= 0 && v < DESKS ? (int)v : otherwise;
}

int ewmh_wanted_desk(Window w, int otherwise)
{
    unsigned long n;
    long *p = get_prop(w, _NET_WM_DESKTOP, XA_CARDINAL, &n);
    const int desk = p ? desk_of(p[0], otherwise) : otherwise;
    if (p) XFree(p);
    return desk;
}

static int by_serial(const void *a, const void *b)
{
    const Client *p = *(Client *const *)a, *q = *(Client *const *)b;
    return p->serial < q->serial ? -1 : p->serial > q->serial;
}

static unsigned long place_before(const Client *c)
{
    unsigned long i = 0;
    while (i < nbefore && (Window)before[i] != c->win) i++;
    return i;
}

static int by_place(const void *a, const void *b)
{
    const Client *p = *(Client *const *)a, *q = *(Client *const *)b;
    const unsigned long i = place_before(p), j = place_before(q);
    if (i != j) return i < j ? -1 : 1;
    return p->win < q->win ? -1 : p->win > q->win;
}

/* 引き継いだウィンドウは、重なり順に見つかる。前の一覧から、開いた順に直す。一覧になければ、番号の順にする */
void ewmh_adopted(void)
{
    int n = 0, i = 0;
    for (Client *c = clients; c; c = c->next) n++;
    Client **p = malloc((n + 1) * sizeof *p);
    if (p) {
        for (Client *c = clients; c; c = c->next) p[i++] = c;
        qsort(p, n, sizeof *p, by_place);
        for (i = 0; i < n; i++) p[i]->serial = i + 1;  /* 後から開くものは、これより大きい */
        free(p);
    }
    if (before) XFree(before);
    before = NULL;
    nbefore = 0;
    ewmh_lists();
}

/* 開いた順の一覧と、後ろからの重なり順の一覧。前回と同じなら送らない */
void ewmh_lists(void)
{
    static long *last;
    static int nlast = -1;
    int n = 0;
    for (Client *c = clients; c; c = c->next) n++;
    Client **p = malloc((n + 1) * sizeof *p);
    long *v = malloc((2 * n + 1) * sizeof *v);
    if (!p || !v) {
        free(p);
        free(v);
        return;
    }
    int i = 0;
    client_rank_all();
    for (int l = LAYER_DESKTOP; l <= LAYER_NOTIFY; l++) {
        int from = i;
        for (Client *c = clients; c; c = c->next)
            if (c->rank == l) p[i++] = c;
        for (int a = from, b = i - 1; a < b; a++, b--) {  /* clients は前から並んでいる */
            Client *t = p[a];
            p[a] = p[b];
            p[b] = t;
        }
    }
    for (i = 0; i < n; i++) v[n + i] = p[i]->win;
    qsort(p, n, sizeof *p, by_serial);
    for (i = 0; i < n; i++) v[i] = p[i]->win;
    free(p);
    if (n == nlast && !memcmp(v, last, 2 * n * sizeof *v)) {
        free(v);
        return;
    }
    session_changed();
    set_root(_NET_CLIENT_LIST, XA_WINDOW, v, n);
    set_root(_NET_CLIENT_LIST_STACKING, XA_WINDOW, v + n, n);
    free(last);
    last = v;
    nlast = n;
}

void ewmh_active(void)
{
    const long w = active ? active->win : None;
    set_root(_NET_ACTIVE_WINDOW, XA_WINDOW, &w, 1);
    for (Client *c = clients; c; c = c->next)
        if (c->shown_active != (c == active)) ewmh_state(c);
}

static bool ours(Atom a)
{
    return a == _NET_WM_STATE_MODAL || a == _NET_WM_STATE_FULLSCREEN || a == _NET_WM_STATE_MAXIMIZED_VERT ||
           a == _NET_WM_STATE_MAXIMIZED_HORZ || a == _NET_WM_STATE_FOCUSED || a == _NET_WM_STATE_HIDDEN;
}

/* いまの状態を _NET_WM_STATE に書く。扱わない状態は、アプリが書いたまま残す */
void ewmh_state(Client *c)
{
    int k = 0;
    unsigned long n;
    long *old = get_prop(c->win, _NET_WM_STATE, XA_ATOM, &n);
    long *v = malloc((n + 6) * sizeof *v);
    if (!v) {
        if (old) XFree(old);
        return;
    }
    /* 再起動で読み直すときに、読む量の上限で切られないように、先に書く */
    if (c->modal) v[k++] = _NET_WM_STATE_MODAL;
    if (c->fullscreen) v[k++] = _NET_WM_STATE_FULLSCREEN;
    if (c->maximized) {
        v[k++] = _NET_WM_STATE_MAXIMIZED_VERT;
        if (c->maximized == FILL_ALL) v[k++] = _NET_WM_STATE_MAXIMIZED_HORZ;  /* 半分に広げたときは、縦だけ */
    }
    if (c->hidden) v[k++] = _NET_WM_STATE_HIDDEN;
    c->shown_active = c == active;
    if (c->shown_active) v[k++] = _NET_WM_STATE_FOCUSED;
    for (unsigned long i = 0; i < n; i++)
        if (!ours(old[i])) v[k++] = old[i];
    if (old) XFree(old);
    XChangeProperty(dpy, c->win, _NET_WM_STATE, XA_ATOM, 32, PropModeReplace, (unsigned char *)v, k);
    free(v);
}

void ewmh_actions(const Client *c)
{
    long v[9];
    int k = 0;
    if (!c->unmanaged_type) {
        v[k++] = _NET_WM_ACTION_MOVE;
        v[k++] = _NET_WM_ACTION_CLOSE;
        v[k++] = _NET_WM_ACTION_FULLSCREEN;
        v[k++] = _NET_WM_ACTION_MINIMIZE;
        v[k++] = _NET_WM_ACTION_CHANGE_DESKTOP;
        if (!c->fixed) {
            v[k++] = _NET_WM_ACTION_RESIZE;
            v[k++] = _NET_WM_ACTION_MAXIMIZE_HORZ;
            v[k++] = _NET_WM_ACTION_MAXIMIZE_VERT;
        }
    }
    XChangeProperty(dpy, c->win, _NET_WM_ALLOWED_ACTIONS, XA_ATOM, 32, PropModeReplace, (unsigned char *)v, k);
}

/* 0: やめる、1: する、2: 反転 */
static bool want(long how, bool now)
{
    return how == 2 ? !now : how == 1;
}

void ewmh_message(const XClientMessageEvent *e)
{
    if (e->format != 32) return;
    const long *l = e->data.l;
    if (e->message_type == _NET_REQUEST_FRAME_EXTENTS) {  /* まだ開いていないウィンドウからも届く */
        client_guess_extents(e->window);
        return;
    }
    if (e->message_type == _NET_CURRENT_DESKTOP && e->window == root) {  /* パネルなどから */
        if (l[0] >= 0 && l[0] < DESKS) client_go_desk(l[0], false);
        return;
    }
    Client *c = client_by_window(e->window);
    if (!c || c->win != e->window) return;
    if (e->message_type == _NET_ACTIVE_WINDOW) {
        if (!c->unmanaged_type) client_raise(c);
    } else if (e->message_type == _NET_WM_DESKTOP) {
        const int desk = desk_of(l[0], DESKS);
        if (desk < DESKS) client_send_desk(c, desk);
    } else if (e->message_type == WM_CHANGE_STATE) {  /* アプリの最小化ボタンなど */
        if (l[0] == IconicState) client_hide(c);
    } else if (e->message_type == _NET_CLOSE_WINDOW) {
        if (client_blocked(c)) client_raise(c);  /* 遮っているモーダルなウィンドウを前に出す */
        else client_close(c, l[0] ? (Time)(uint32_t)l[0] : last_time);
    } else if (e->message_type == _NET_WM_STATE) {
        if (l[0] < 0 || l[0] > 2 || c->unmanaged_type) return;
        Atom a = l[1], b = l[2];
#define HAS(s) (a == (s) || b == (s))
        const bool vert = HAS(_NET_WM_STATE_MAXIMIZED_VERT), horz = HAS(_NET_WM_STATE_MAXIMIZED_HORZ);
        /* 縦と横は別々には扱わない。両方が指定されていても、反転は 1 回だけ。ただし、半分に寄せたものは縦だけが付いて
           いるので、片方だけの要求では、変わらないことがある */
        const bool half = c->maximized && c->maximized != FILL_ALL;
        const bool same = half && vert != horz && (vert ? l[0] == 1 : l[0] == 0);
        const bool now = half ? vert && !horz : c->maximized != FILL_NONE;
        if ((vert || horz) && !same) client_set_maximized(c, want(l[0], now) ? FILL_ALL : FILL_NONE);
        if (HAS(_NET_WM_STATE_FULLSCREEN)) client_set_fullscreen(c, want(l[0], c->fullscreen));
        if (HAS(_NET_WM_STATE_MODAL)) client_set_modal(c, want(l[0], c->modal));
#undef HAS
    } else if (e->message_type == _NET_WM_MOVERESIZE) {
        drag_request(c, l[0], l[1], l[2], l[3]);
    }
}
