/* アプリのウィンドウの管理 (枠を付ける、重なり順、フォーカス、大きさ) */
#include "sxw.h"
#include <X11/extensions/shape.h>
#include <X11/Xatom.h>
#include <stdlib.h>
#include <string.h>

#define MAX_SIZE 30000  /* X のウィンドウの大きさの上限 (32767) から、枠の分の余裕を引いた値 */

static unsigned long last_serial;  /* 最後に開いたウィンドウの番号 */
static Client *focused;  /* 最後にフォーカスを移したウィンドウ */

static void set_extents(Client *c)
{
    Extents e = frame_extents(c);
    long v[4] = {e.l, e.r, e.t, e.b};
    XChangeProperty(dpy, c->win, _NET_FRAME_EXTENTS, XA_CARDINAL, 32, PropModeReplace, (unsigned char *)v, 4);
}

static void set_state(Client *c, long state)
{
    long v[2] = {state, None};
    XChangeProperty(dpy, c->win, WM_STATE, WM_STATE, 32, PropModeReplace, (unsigned char *)v, 2);
}

int desk_now;

bool client_shown(const Client *c)
{
    return !c->hidden && (c->desk < 0 || c->desk == desk_now);
}

static void put_desk(Client *c, int desk)
{
    if (c->desk == desk) return;
    c->desk = desk;
    trap_errors();
    ewmh_client_desk(c);
    untrap_errors();
}

Client *client_by_window(Window w)
{
    for (Client *c = clients; c; c = c->next)
        if (c->win == w || c->frame == w) return c;
    return NULL;
}

/* WM_TRANSIENT_FOR が指すウィンドウ。枠の ID を指していても親とはみなさない */
static Client *transient_target(const Client *c)
{
    for (Client *p = c->transient_for ? clients : NULL; p; p = p->next)
        if (p->win == c->transient_for) return p;
    return NULL;
}

/* 管理しているウィンドウか、その WM_TRANSIENT_FOR が変わったら真にする */
static bool families_stale;
static bool circles_stale;  /* 遮り合っている組を、求め直す。親子、グループ、モーダル、開いた順のどれかが変わったとき */

/* c の親。c から親をたどって c に戻る (循環している) ときは、親がないものとして扱う */
static Client *parent_of(const Client *c)
{
    if (families_stale) {
        families_stale = false;
        int n = 0;
        for (Client *k = clients; k; k = k->next, n++) k->parent = transient_target(k);
        for (Client *k = clients; k; k = k->next) {
            const Client *q = k->parent;
            for (int i = 0; q && q != k && i < n; i++) q = q->parent;
            k->looped = q == k;
        }
        for (Client *k = clients; k; k = k->next)
            if (k->looped) k->parent = NULL;
    }
    return c->parent;
}

/* プロパティを 32 ビットの列で読む。読めなければ NULL。戻り値は XFree する */
long *get_prop(Window w, Atom prop, Atom type, unsigned long *n)
{
    Atom t;
    int fmt;
    unsigned long left;
    unsigned char *p = NULL;
    *n = 0;
    if (XGetWindowProperty(dpy, w, prop, 0, (1 << 16) + 8, False, type, &t, &fmt, n, &left, &p) != Success || fmt != 32 || !*n) {
        if (p) XFree(p);
        *n = 0;
        return NULL;
    }
    return (long *)p;
}

static void read_title(Client *c)
{
    char *s = NULL;
    Atom t;
    int fmt;
    unsigned long n, left;
    unsigned char *p = NULL;
    if (XGetWindowProperty(dpy, c->win, _NET_WM_NAME, 0, 1024, False, UTF8_STRING, &t, &fmt, &n, &left, &p) == Success &&
        p && fmt == 8 && n)
        s = strndup((char *)p, n);
    if (p) XFree(p);
    XTextProperty tp = {0};  /* 大きすぎるものは途中まで */
    if (!s && XGetWindowProperty(dpy, c->win, XA_WM_NAME, 0, 1024, False, AnyPropertyType, &tp.encoding, &tp.format,
                                 &tp.nitems, &left, &tp.value) == Success && tp.value && tp.format == 8) {
        char **list = NULL;
        int cnt = 0;
        if (Xutf8TextPropertyToTextList(dpy, &tp, &list, &cnt) >= Success && cnt > 0) s = strdup(list[0]);
        if (list) XFreeStringList(list);
    }
    if (tp.value) XFree(tp.value);
    free(c->title);
    c->title = s;
}

static void read_hints(Client *c)
{
    long given;
    if (!XGetWMNormalHints(dpy, c->win, &c->hints, &given)) c->hints.flags = 0;
    /* 負の値や大きすぎる値を、計算があふれないように直す */
    int *v[] = {&c->hints.min_width, &c->hints.min_height, &c->hints.max_width, &c->hints.max_height, &c->hints.base_width,
                &c->hints.base_height, &c->hints.width_inc, &c->hints.height_inc};
    for (size_t i = 0; i < sizeof v / sizeof *v; i++) *v[i] = *v[i] < 0 ? 0 : *v[i] > 2 * MAX_SIZE ? 2 * MAX_SIZE : *v[i];
}

static void read_protocols(Client *c)
{
    Atom *p = NULL;
    int n = 0;
    c->take_focus = c->delete_window = false;
    if (XGetWMProtocols(dpy, c->win, &p, &n)) {
        for (int i = 0; i < n; i++) {
            if (p[i] == WM_TAKE_FOCUS) c->take_focus = true;
            if (p[i] == WM_DELETE_WINDOW) c->delete_window = true;
        }
        XFree(p);
    }
}

static void read_wm_hints(Client *c)
{
    XWMHints *h = XGetWMHints(dpy, c->win);
    c->input_hint = !h || !(h->flags & InputHint) || h->input;
    circles_stale = true;
    c->group = h && h->flags & WindowGroupHint ? h->window_group : None;
    if (h) XFree(h);
}

static void read_type(Client *c)
{
    unsigned long n;
    Window t = None;
    c->transient_for = XGetTransientForHint(dpy, c->win, &t) ? t : None;
    c->parent = transient_target(c);  /* まだ一覧に入れていないとき */
    families_stale = circles_stale = true;
    c->modal = c->unmanaged_type = false;
    c->dialog = t != None;
    c->layer = LAYER_NORMAL;
    /* 種類は、優先するものから順に並んでいる。知っている最初のものに従う */
    long *p = get_prop(c->win, _NET_WM_WINDOW_TYPE, XA_ATOM, &n);
    for (unsigned long i = 0; i < n; i++) {
        Atom a = p[i];
        bool dialog = a == _NET_WM_WINDOW_TYPE_DIALOG, desktop = a == _NET_WM_WINDOW_TYPE_DESKTOP;
        bool dock = a == _NET_WM_WINDOW_TYPE_DOCK, notify = a == _NET_WM_WINDOW_TYPE_NOTIFICATION;
        bool splash = a == _NET_WM_WINDOW_TYPE_SPLASH;
        if (!dialog && !desktop && !dock && !notify && !splash && a != _NET_WM_WINDOW_TYPE_NORMAL &&
            a != _NET_WM_WINDOW_TYPE_UTILITY && a != _NET_WM_WINDOW_TYPE_TOOLBAR && a != _NET_WM_WINDOW_TYPE_MENU)
            continue;
        c->dialog = dialog;
        c->unmanaged_type = desktop || dock || notify || splash;
        if (desktop) c->layer = LAYER_DESKTOP;
        if (dock) c->layer = LAYER_DOCK;
        if (notify) c->layer = LAYER_NOTIFY;
        break;
    }
    if (p) XFree(p);
    p = get_prop(c->win, _NET_WM_STATE, XA_ATOM, &n);
    for (unsigned long i = 0; i < n; i++)
        if ((Atom)p[i] == _NET_WM_STATE_MODAL) c->modal = true;
    if (p) XFree(p);
    /* 自分で枠を描くアプリ (GTK など) は、ここで枠なしを指定する */
    p = get_prop(c->win, _MOTIF_WM_HINTS, AnyPropertyType, &n);
    c->undecorated = p && n >= 3 && (p[0] & 2) && p[2] == 0;
    if (p) XFree(p);
}

static FrameType choose_type(Client *c)
{
    const XSizeHints *s = &c->hints;
    bool min = s->flags & PMinSize;  /* 最小がなければ PBaseSize で代える */
    int w = min ? s->min_width : s->base_width, h = min ? s->min_height : s->base_height;
    c->fixed = (s->flags & (PMinSize | PBaseSize)) && (s->flags & PMaxSize) && s->max_width > 0 &&
               s->max_height > 0 && w >= s->max_width && h >= s->max_height;
    if (c->undecorated || c->unmanaged_type || c->fullscreen) return FRAME_NONE;
    if (!c->fixed) return FRAME_NORMAL;
    return c->dialog ? FRAME_DIALOG : FRAME_FIXED;
}

static int fit(int want, int min, int max, int base, int inc)
{
    if (min > MAX_SIZE) min = MAX_SIZE;
    if (min < 1) min = 1;
    long long v = want > MAX_SIZE ? MAX_SIZE : want;
    if (max > 0 && v > max) v = max;
    if (v < min) v = min;
    if (inc > 1) {
        v -= ((v - base) % inc + inc) % inc;
        if (v < min) v += inc;
        if ((max > 0 && v > max) || v > MAX_SIZE) v = min;  /* 最小と最大の間に、刻みに合う値がない */
    }
    return v;
}

/* 縦横比の指定があり、満たせる値になっているか */
bool aspect_valid(const XSizeHints *s)
{
    return s->flags & PAspect && s->min_aspect.x > 0 && s->min_aspect.y > 0 && s->max_aspect.x > 0 && s->max_aspect.y > 0 &&
           (long long)s->min_aspect.x * s->max_aspect.y <= (long long)s->max_aspect.x * s->min_aspect.y;
}

/* 縦横比が指定の範囲にあるか。画素に丸めた 1 画素未満のずれは認める。そうしないと、同じ大きさに当てはめ直すたびに縮む */
static bool aspect_ok(const XSizeHints *s, int w, int h)
{
    double dw = w - (s->flags & PBaseSize ? s->base_width : 0), dh = h - (s->flags & PBaseSize ? s->base_height : 0);
    double min = (double)s->min_aspect.x / s->min_aspect.y, max = (double)s->max_aspect.x / s->max_aspect.y;
    return (dw + 1 > dh * min || dh - 1 < dw / min) && (dw - 1 < dh * max || dh + 1 > dw / max);
}

/* 縦横比の指定に収まるまで、長すぎる辺を縮める。最小 (minw、minh) を下回るときは、もう一方を伸ばす */
static void fit_aspect(const XSizeHints *s, int minw, int minh, int maxw, int maxh, int *w, int *h)
{
    if (!aspect_valid(s)) return;
    double bw = s->flags & PBaseSize ? s->base_width : 0, bh = s->flags & PBaseSize ? s->base_height : 0;
    double min = (double)s->min_aspect.x / s->min_aspect.y, max = (double)s->max_aspect.x / s->max_aspect.y;
    if (maxw > 0 && *w > maxw) *w = maxw;
    if (maxh > 0 && *h > maxh) *h = maxh;
    if (*w < minw) *w = minw;
    if (*h < minh) *h = minh;
    double dw = *w - bw, dh = *h - bh;
    if (dw < 0 || dh < 0 || dw + dh < 1) return;
    if (aspect_ok(s, *w, *h)) return;
    if (dw < dh * min) {
        dh = dw / min;
        if (dh + bh < minh) dh = minh - bh, dw = dh * min;
    } else if (dw > dh * max) {
        dw = dh * max;
        if (dw + bw < minw) dw = minw - bw, dh = dw / max;
    } else {
        return;
    }
    *w = dw + bw > MAX_SIZE ? MAX_SIZE : (int)(dw + bw + 0.5);
    *h = dh + bh > MAX_SIZE ? MAX_SIZE : (int)(dh + bh + 0.5);
}

/* 幅が dw のときに aspect_ok になる高さの範囲 */
static void aspect_range(const XSizeHints *s, long long dw, long long *lo, long long *hi)
{
    const long long ax = s->min_aspect.x, ay = s->min_aspect.y, bx = s->max_aspect.x, by = s->max_aspect.y;
    long long a = dw * by / bx, b = (dw - 1) * by / bx + 1;
    *lo = a < b ? a : b;
    a = (dw * ay + ax - 1) / ax, b = ((dw + 1) * ay + ax - 1) / ax - 1;
    *hi = a > b ? a : b;
}

/* 刻みに丸めて縦横比が範囲を外れたとき、両方に合う大きさを、小さい側から先に探す。なければ丸めた大きさのまま */
static void fit_aspect_grid(const XSizeHints *s, int minw, int minh, int maxw, int maxh, int bw, int bh,
                            int iw, int ih, int *w, int *h)
{
    if (!aspect_valid(s)) return;
    int ow = s->flags & PBaseSize ? s->base_width : 0, oh = s->flags & PBaseSize ? s->base_height : 0;
    if (*w == ow && *h == oh) return;
    if (*w > ow && *h > oh && aspect_ok(s, *w, *h)) return;
    if (iw < 1) iw = 1;
    if (ih < 1) ih = 1;
    for (long long x = *w; x >= minw && x >= bw && x > ow; x -= iw) {
        long long lo, hi;
        aspect_range(s, x - ow, &lo, &hi);
        lo += oh, hi += oh;
        if (hi > *h) hi = *h;
        if (hi > bh) hi -= (hi - bh) % ih;
        if (hi >= lo && hi >= minh && hi >= bh && hi > oh) {
            *w = x;
            *h = hi;
            return;
        }
    }
    if (ow >= minw && oh >= minh && ow > 0 && oh > 0 && ow <= *w && oh <= *h) {  /* 基準の大きさは、縦横比の計算に入らない */
        *w = ow;
        *h = oh;
        return;
    }
    /* 小さくする側になければ、大きくする側を探す */
    if (maxw < 1 || maxw > MAX_SIZE) maxw = MAX_SIZE;
    if (maxh < 1 || maxh > MAX_SIZE) maxh = MAX_SIZE;
    for (long long x = *w; x <= maxw; x += iw) {
        if (x <= ow) continue;
        long long lo, hi, y = *h;
        aspect_range(s, x - ow, &lo, &hi);
        lo += oh, hi += oh;
        if (y < lo) y += (lo - y + ih - 1) / ih * ih;
        if (y <= hi && y <= maxh) {
            *w = x;
            *h = y;
            return;
        }
    }
}

static void constrain(const Client *c, int min_w, int *w, int *h)
{
    const XSizeHints *s = &c->hints;
    int minw = 0, minh = 0, maxw = 0, maxh = 0, bw = 0, bh = 0, iw = 0, ih = 0;
    if (s->flags & PMinSize) minw = bw = s->min_width, minh = bh = s->min_height;
    if (s->flags & PBaseSize) {
        bw = s->base_width, bh = s->base_height;
        if (!(s->flags & PMinSize)) minw = bw, minh = bh;
    }
    if (s->flags & PMaxSize) maxw = s->max_width, maxh = s->max_height;
    if (s->flags & PResizeInc) iw = s->width_inc, ih = s->height_inc;
    if (maxw > 0 && min_w > maxw) min_w = maxw;
    int app_minw = minw;
    if (minw < min_w) minw = min_w;
    if (minw < 1) minw = 1;
    if (minh < 1) minh = 1;
    fit_aspect(s, minw, minh, maxw, maxh, w, h);
    int own = fit(*w, app_minw, maxw, bw, iw);
    *w = fit(*w, minw, maxw, bw, iw);
    /* min_w と刻みが両立しなければ、アプリの指定を優先する */
    if (iw > 1 && (*w - bw) % iw && (own - bw) % iw == 0) *w = own;
    *h = fit(*h, minh, maxh, bh, ih);
    if (s->flags & PAspect && (iw > 1 || ih > 1)) fit_aspect_grid(s, minw, minh, maxw, maxh, bw, bh, iw, ih, w, h);
}

/* アプリが求める最小、最大、刻み、縦横比に合わせる。min_w はそれとは別の幅の下限で、縦横比と両立しなければ使わない */
void client_constrain(const Client *c, int min_w, int *w, int *h)
{
    const int w0 = *w, h0 = *h;
    constrain(c, min_w, w, h);
    if (min_w < 1 || !aspect_valid(&c->hints) || aspect_ok(&c->hints, *w, *h)) return;
    int w1 = w0, h1 = h0;
    constrain(c, 0, &w1, &h1);
    if (aspect_ok(&c->hints, w1, h1)) *w = w1, *h = h1;
}

/* 最小と最大だけを当てはめる */
void client_limit(Client *c, int min_w, int *w, int *h)
{
    XSizeHints hints = c->hints;
    c->hints.flags &= ~(PResizeInc | PAspect);
    client_constrain(c, min_w, w, h);
    c->hints = hints;
}

static void fit_limits(Client *c, int *w, int *h)
{
    client_limit(c, 0, w, h);
}

void client_send_configure(const Client *c)
{
    Extents e = frame_extents(c);
    XEvent ev = {.xconfigure = {.type = ConfigureNotify, .display = dpy, .event = c->win, .window = c->win,
                                .x = c->x + e.l - c->old_border, .y = c->y + e.t - c->old_border,
                                .width = c->w, .height = c->h, .border_width = c->old_border}};
    XSendEvent(dpy, c->win, False, StructureNotifyMask, &ev);
}

/* 幅が fw の枠の位置を、タイトルバーがモニターの外に出て、つかめなくならないように直す */
void client_reachable(int fw, int *x, int *y)
{
    const int keep = 16 * scale;
    desktop_clear_launcher(fw, x, *y);
    if (monitor_shows(*x, *y, fw, keep)) return;
    Rect m = monitor_at(*x + fw / 2, *y + keep / 2);
    if (*x > m.x + m.w - keep) *x = m.x + m.w - keep;
    if (*x < m.x + keep - fw) *x = m.x + keep - fw;
    if (*y > m.y + m.h - keep) *y = m.y + m.h - keep;
    if (*y < m.y) *y = m.y;
    desktop_clear_launcher(fw, x, *y);
}

void client_keep_reachable(Client *c)
{
    Extents e = frame_extents(c);
    int x = c->x, y = c->y;
    client_reachable(e.l + c->w + e.r, &x, &y);
    if (x != c->x || y != c->y) client_place(c, x, y, c->w, c->h);
}

void client_place(Client *c, int x, int y, int w, int h)
{
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    if (w > MAX_SIZE) w = MAX_SIZE;
    if (h > MAX_SIZE) h = MAX_SIZE;
    Extents e = frame_extents(c);
    if (x != c->x || y != c->y) {
        c->dx = c->dy = 0;
        c->unmoved = c->filled = false;
    }
    c->x = x;
    c->y = y;
    c->w = w;
    c->h = h;
    XMoveResizeWindow(dpy, c->frame, x, y, e.l + w + e.r, e.t + h + e.b);
    XMoveResizeWindow(dpy, c->win, e.l, e.t, w, h);
    frame_shape(c);
    client_send_configure(c);
    session_changed();
    frame_draw(c);
    drag_refresh(c);
}

/* アプリの都合で大きさを変える。それに伴って位置がずれても、起動する前の位置に戻すための差は変わらない */
static void place_resized(Client *c, int x, int y, int w, int h)
{
    int dx = c->dx, dy = c->dy;
    bool unmoved = c->unmoved;
    client_place(c, x, y, w, h);
    c->dx = dx;
    c->dy = dy;
    c->unmoved = unmoved;
}

static Rect fill_size(Client *c, Fill how, Rect home, int *w, int *h);
static void shrink_moved(Client *c);

/* 位置をアプリに任せるウィンドウか。パネルなどは、画面の端に隠れていることもある */
static bool app_places(const Client *c)
{
    return c->unmanaged_type && c->layer != LAYER_NORMAL;
}

static bool group_stops(const Client *k, const Client *c);
static bool group_modal(const Client *k);
static bool descends(const Client *c, const Client *a);

/* グループに対してモーダルなウィンドウを、遮るウィンドウより前に置く。子孫も一緒に動かす */
static void order_modals(void)
{
    int n = 0;
    for (Client *c = clients; c; c = c->next) n++;
    while (n--) {
        Client *at = NULL, *m = NULL;
        for (Client *k = clients; k && !m; k = k->next)
            for (Client *j = k->next; j && !m; j = j->next)
                if (group_stops(j, k)) m = j, at = k;
        if (!m) return;
        Client *in = NULL, **it = &in, **p = &clients;
        bool behind = false;  /* すでに at より前にある子孫は、動かすと、間にあるほかのウィンドウの後ろに移ってしまう */
        for (Client *k = clients; k; k = k->next) {
            if (k == at) behind = true;
            k->mark = behind && (k == m || descends(k, m));
        }
        for (p = &clients; *p;) {
            Client *k = *p;
            if (k->mark) *p = k->next, *it = k, it = &k->next;
            else p = &k->next;
        }
        *it = at;
        for (p = &clients; *p != at; p = &(*p)->next) ;
        *p = in;
    }
}

/* 全画面表示のウィンドウ f を前に出すか。f か子孫か、f を遮るモーダルなウィンドウがアクティブの間だけ */
static bool full_front(const Client *f)
{
    if (!f->fullscreen) return false;
    for (const Client *p = active; p; p = parent_of(p))
        if (p == f || group_stops(p, f)) return true;
    return false;
}

/* 種類による前後。親があれば、祖先のうち一番前になるものに合わせる */
static int type_layer(const Client *c)
{
    int l = c->layer;
    for (const Client *p = c; (p = parent_of(p));)
        if ((int)p->layer > l) l = p->layer;
    for (const Client *f = clients; f && l < LAYER_FULL; f = f->next) {
        if (!full_front(f)) continue;
        for (const Client *p = c; p; p = parent_of(p))
            if (p == f || group_stops(p, f)) l = LAYER_FULL;
    }
    return l;
}

/* 重なり順での前後を、すべてのウィンドウについて rank に入れる。グループに対してモーダルなウィンドウと子孫は、
   遮るウィンドウのうち一番前のものにも合わせる */
static void rank_all(void)
{
    bool any = false;
    for (Client *c = clients; c; c = c->next) {
        c->rank = type_layer(c);
        if (group_modal(c)) any = true;
    }
    /* 前に出したウィンドウの子孫や、それを遮るモーダルも前に出す。変わらなくなるまで繰り返す */
    while (any) {
        any = false;
        for (Client *c = clients; c; c = c->next) {
            const Client *p = parent_of(c);
            int l = p && p->rank > c->rank ? p->rank : c->rank;
            for (const Client *k = group_modal(c) ? clients : NULL; k; k = k->next)
                if (k->rank > l && group_stops(c, k)) l = k->rank;
            if (l > c->rank) {
                c->rank = l;
                any = true;
            }
        }
    }
}

void client_rank_all(void)
{
    rank_all();
}

static void restack(void)
{
    order_modals();
    desktop_tray();
    ewmh_lists();
    int n = 0;
    for (Client *c = clients; c; c = c->next) n++;
    if (!n) return;
    Window *w = malloc((n + 2 + SHORTCUTS) * sizeof *w);
    if (!w) return;
    n = 0;
    rank_all();
    for (int l = LAYER_NOTIFY; l >= LAYER_DESKTOP; l--) {
        if (l == LAYER_DOCK && launcher) w[n++] = launcher, w[n++] = tray;
        for (int i = 0; l == LAYER_DESKTOP && shortcut[0] && i < SHORTCUTS; i++) w[n++] = shortcut[i];
        for (Client *c = clients; c; c = c->next)
            if (c->rank == l) w[n++] = c->frame;
    }
    /* 一番前のものは、前回の並びで一番前だった枠のすぐ前に置く。XRaiseWindow を使うと、
       アプリが開いているメニュー (override_redirect) より前に出てしまう */
    static Window *last;
    static int nlast;
    Window below = None;
    for (int i = 0; i < nlast && !below; i++)
        for (int j = 0; j < n; j++)
            if (last[i] == w[j]) below = w[j];
    if (!below) XRaiseWindow(dpy, w[0]);
    else if (below != w[0])
        XConfigureWindow(dpy, w[0], CWSibling | CWStackMode, &(XWindowChanges){.sibling = below, .stack_mode = Above});
    XRestackWindows(dpy, w, n);
    menu_raise();
    volume_raise();
    free(last);
    last = w;
    nlast = n;
}

/* アクティブにできるウィンドウのうち、画面で一番前にあるもの */
static Client *front_usable(void)
{
    rank_all();
    for (int l = LAYER_NOTIFY; l >= LAYER_DESKTOP; l--)
        for (Client *c = clients; c; c = c->next)
            if (!c->unmanaged_type && client_shown(c) && c->rank == l) return c;
    return NULL;
}

/* アクティブにできるウィンドウのうち、c かそれより後ろで一番前のもの */
static Client *usable(Client *c)
{
    while (c && (c->unmanaged_type || !client_shown(c))) c = c->next;
    return c;
}

/* c が a の子孫か */
static bool descends(const Client *c, const Client *a)
{
    while ((c = parent_of(c)))
        if (c == a) return true;
    return false;
}

/* 親をたどって、一番上の親を返す */
static Client *top_parent(const Client *c)
{
    for (const Client *p = c; p; p = parent_of(p)) c = p;
    return (Client *)c;
}

static bool group_modal(const Client *k)
{
    return k->modal && !k->unmanaged_type && (!k->transient_for || k->transient_for == root) && k->group;
}

/* k が、グループに対してモーダルなウィンドウとして c を遮るか。k より後から開いた同じようなウィンドウと、
   その子孫は遮らない */
static bool group_blocks(const Client *k, const Client *c)
{
    if (k == c || c->unmanaged_type || !group_modal(k) || k->group != c->group || descends(c, k)) return false;
    const Client *t = top_parent(c);
    return !(group_modal(t) && t->group == k->group && t->serial > k->serial);
}

/* k がモーダルとして c を遮るか */
static bool covers(const Client *k, const Client *c)
{
    return k != c && k->modal && !k->unmanaged_type && !c->unmanaged_type && (parent_of(k) == c || group_blocks(k, c));
}

/* 遮るウィンドウをたどって戻ってこられるものどうしに、同じ circle の番号を付ける (Tarjan の強連結成分) */
static int visited, circles;
static Client *chain;

static void find_circle(Client *c)
{
    c->order = c->low = ++visited;
    c->below = chain;
    chain = c;
    c->on_chain = true;
    for (Client *k = clients; k; k = k->next) {
        if (!covers(k, c)) continue;
        if (!k->order) find_circle(k);
        if (k->on_chain && k->low < c->low) c->low = k->low;
    }
    if (c->low != c->order) return;
    circles++;
    for (Client *k = NULL; k != c;) {
        k = chain;
        chain = k->below;
        k->on_chain = false;
        k->circle = circles;
    }
}

/* k が c を遮るか。互いに遮り合っていると、どれも操作できなくなるので、その間では遮らないものとする */
static bool blocks(const Client *k, const Client *c)
{
    if (!covers(k, c)) return false;
    if (circles_stale) {
        circles_stale = false;
        visited = circles = 0;
        for (Client *j = clients; j; j = j->next) j->order = 0;
        for (Client *j = clients; j; j = j->next)
            if (!j->order) find_circle(j);
    }
    return k->circle != c->circle;
}

/* k が、グループに対してモーダルなウィンドウとして c を遮るか。互いに遮り合っているものは除く */
static bool group_stops(const Client *k, const Client *c)
{
    return group_blocks(k, c) && blocks(k, c);
}

/* c の代わりにアクティブにするモーダルなウィンドウ。なければ c */
static Client *modal_for(Client *c)
{
    Client *top = c;
    bool ranked = false;
    for (Client *k = clients; k; k = k->next) {
        if (!blocks(k, c)) continue;
        if (top != c && !ranked) {
            rank_all();
            ranked = true;
        }
        if (top == c || k->rank > top->rank) top = k;
    }
    return top;
}

/* 前に出す必要のあるウィンドウが、最初のクリックを受け取れるようにする */
static bool focus_away;  /* アクティブなウィンドウのフォーカスを、ほかのアプリが取った */
static bool hushed;      /* アクティブなウィンドウを遮るウィンドウが、アクティブにならずに開いた */

static void update_grabs(void)
{
    bool covered = focus_away || (active && hushed && modal_for(active) != active);  /* クリックで前に出せるウィンドウが、アクティブなウィンドウより前にある */
    if (active) rank_all();
    for (Client *c = clients; c && active && c != active; c = c->next)
        if (client_shown(c) && c->rank <= active->rank && !descends(c, active)) covered = true;
    for (Client *c = clients; c; c = c->next) {
        /* 変わらないときに解除してかけ直すと、その間に押されたボタンを受け取れない */
        bool grab = (c != active || covered) && !c->unmanaged_type;
        if (grab == c->grabbed) continue;
        c->grabbed = grab;
        /* アプリが自分のウィンドウで一部のボタンをグラブしていても失敗しないように、枠でグラブする */
        if (!grab)
            XUngrabButton(dpy, AnyButton, AnyModifier, c->frame);
        else
            XGrabButton(dpy, AnyButton, AnyModifier, c->frame, False, ButtonPressMask | ButtonReleaseMask | ButtonMotionMask,
                        GrabModeSync, GrabModeAsync, None, None);
    }
}

/* アクティブなウィンドウがフォーカスを失った。次にクリックされたときに戻せるように、クリックを受け取る */
void client_focus_lost(const Client *c)
{
    if (c != active || focus_away) return;
    focus_away = true;
    update_grabs();
}

static bool accepts_input(const Client *c)
{
    return c->input_hint || c->take_focus;
}

/* w を含む、管理しているウィンドウ */
static Client *holder_of(Window w)
{
    Window r, parent, *kids;
    unsigned int n;
    Client *c = NULL;
    trap_errors();
    while (w != None && w != PointerRoot && w != root && !(c = client_by_window(w))) {
        if (!XQueryTree(dpy, w, &r, &parent, &kids, &n)) break;
        if (kids) XFree(kids);
        w = parent;
    }
    untrap_errors();
    return c;
}

/* 入力を受け取らないモーダルなウィンドウがアクティブな間と、アクティブなウィンドウを遮るウィンドウがアクティブにならずに
   開いた間は、どのアプリにもキー入力を届けない */
static bool mute(void)
{
    if (active && hushed && modal_for(active) != active) return true;
    return active && active->modal && !accepts_input(active);
}

/* アクティブなウィンドウに合わせて、キーボードフォーカスを移す。WM_TAKE_FOCUS だけを送ったときは、アプリが移すまで
   前のウィンドウに残っているので、誰が持っているかは、いつもサーバーに聞く。
   push が偽なら、アプリが自分で移した先が差し支えのないウィンドウであれば、そのままにする */
static void settle_focus(bool push)
{
    Window w;
    int revert;
    XGetInputFocus(dpy, &w, &revert);
    /* 持っていたウィンドウが消えると PointerRoot になり、ポインターの下のアプリに入力が届いてしまう */
    bool nowhere = w == None || w == PointerRoot || w == root || w == no_focus;
    Client *holder = nowhere ? NULL : holder_of(w);
    /* 入力欄が隠れると、サーバーが枠に移すことがある。枠に届いたキーは、どのアプリにも届かない */
    if (holder && w == holder->frame) nowhere = true, holder = NULL;
    bool bad = nowhere || mute() || (holder && holder != active && (!client_shown(holder) || modal_for(holder) != holder));
    Client *c = active;
    if (c && (mute() || !accepts_input(c))) {  /* 受け取らないウィンドウでは、元のウィンドウに残す */
        if (!nowhere && !holder && !mute()) return;  /* 管理していないポップアップなどが持っている */
        c = mute() ? NULL : holder ? holder : focused;
        if (c && (!accepts_input(c) || c->unmanaged_type || !client_shown(c) || modal_for(c) != c)) c = NULL;
    }
    bool away = false;
    if (!c && w == no_focus) {
        focused = NULL;
    } else if (c && holder == c) {  /* 中の入力欄が持っていることもある */
        focused = c;
    } else if (!push && !bad) {
        away = c && c == active;
    } else {
        Time now = server_time();
        focused = c;
        if (c && c->input_hint) XSetInputFocus(dpy, c->win, RevertToPointerRoot, now);
        else if (!c || bad) XSetInputFocus(dpy, no_focus, RevertToPointerRoot, now);
        if (c && c->take_focus) {
            XEvent ev = {.xclient = {.type = ClientMessage, .window = c->win, .message_type = WM_PROTOCOLS, .format = 32}};
            ev.xclient.data.l[0] = WM_TAKE_FOCUS;
            ev.xclient.data.l[1] = now;
            XSendEvent(dpy, c->win, False, NoEventMask, &ev);
        }
        /* WM_TAKE_FOCUS を送るだけのときは、アプリがフォーカスを移すまで、クリックのたびに送り直せるようにしておく */
        away = c && c == active && !c->input_hint;
    }
    if (away != focus_away) {
        focus_away = away;
        update_grabs();
    }
}

/* a をアクティブにし、フォーカスを移す。重なり順は変えない */
static void activate(Client *a, bool push)
{
    hushed = false;
    if (a != active) {
        focus_away = false;
        push = true;
    }
    active = a;
    drag_check();
    restack();
    ewmh_active();
    update_grabs();
    for (Client *c = clients; c; c = c->next) frame_draw(c);
    settle_focus(push);
}

/* c がフォーカスを得た。モーダルなウィンドウに遮られているのに自分で取ったのなら、取り返す */
void client_focus_gained(Client *c)
{
    if (c == active && !mute()) {
        if (focus_away) settle_focus(false);
    } else if (mute() || (active && modal_for(c) != c)) {
        settle_focus(true);
    } else if (active && !accepts_input(active)) {
        focused = c;
    }
}

/* 管理していないウィンドウの間でフォーカスが動いたか、どこにもなくなった */
void client_focus_moved(void)
{
    settle_focus(false);
}

static void unlink_client(Client *c)
{
    for (Client **p = &clients; *p; p = &(*p)->next)
        if (*p == c) {
            *p = c->next;
            families_stale = circles_stale = true;
            return;
        }
}

/* mark の付いたウィンドウを、重なり順を保ったまま一番前 (front) か一番後ろに集める */
static void move_marked(bool front)
{
    Client *in = NULL, **it = &in, *out = NULL, **ot = &out;
    for (Client *k = clients; k; k = k->next) {
        if (k->mark) *it = k, it = &k->next;
        else *ot = k, ot = &k->next;
    }
    *it = *ot = NULL;
    if (front) *it = out, clients = in;
    else *ot = in, clients = out;
    /* 片方が空のとき */
    if (!clients) clients = front ? out : in;
}

/* c を最前面に出す。子孫は、いまの重なり順のまま c より前に置く */
static void to_front(Client *c)
{
    for (Client *k = clients; k; k = k->next) k->mark = k == c || descends(k, c);
    move_marked(true);
    for (Client *k = clients; k; k = k->next) k->mark = k != c && descends(k, c);
    move_marked(true);
}

/* c と、その親子と、モーダルで遮る、遮られる関係にあるウィンドウに mark を付ける */
static void mark_linked(const Client *c)
{
    const Client *family = top_parent(c);
    for (Client *k = clients; k; k = k->next) k->mark = top_parent(k) == family;
    for (bool again = true; again;) {
        again = false;
        for (Client *k = clients; k; k = k->next)
            for (Client *j = clients; j; j = j->next) {
                if (k->mark == j->mark || !(group_stops(k, j) || group_stops(j, k) || top_parent(k) == top_parent(j)))
                    continue;
                k->mark = j->mark = again = true;
            }
    }
}

/* 左端のアイコンが増えて、タイトルバーがその後ろに入ったものを、見える位置に動かす */
static void clear_icons(void)
{
    for (Client *k = clients; k; k = k->next)
        if (k->mapped && client_shown(k) && !app_places(k) && !k->maximized && !k->fullscreen) client_keep_reachable(k);
}

/* 出すことになったウィンドウを、画面に出す */
static void map_shown(void)
{
    desktop_tray();  /* 出すもの自身のアイコンは避けない */
    for (Client *k = clients; k; k = k->next) {
        if (k->mapped || !client_shown(k)) continue;
        k->mapped = true;
        if (!app_places(k) && !k->maximized && !k->fullscreen) client_keep_reachable(k);
        trap_errors();
        XMapWindow(dpy, k->win);
        set_state(k, NormalState);
        ewmh_state(k);
        XMapWindow(dpy, k->frame);
        untrap_errors();
    }
}

/* アプリのウィンドウも消す (ICCCM 4.1.4)。もう消えていれば UnmapNotify は届かないので、サーバーをグラブして確かめる */
static void unmap_client(Client *c)
{
    XWindowAttributes a;
    c->mapped = false;
    trap_errors();
    if (XGetWindowAttributes(dpy, c->win, &a) && a.map_state != IsUnmapped) {
        c->ignore_unmap++;
        XUnmapWindow(dpy, c->win);
    }
    XUnmapWindow(dpy, c->frame);
    set_state(c, IconicState);
    ewmh_state(c);
    untrap_errors();
}

/* 隠したものと、別の画面にあるものを、画面から消す */
static void unmap_gone(void)
{
    bool any = false;
    for (const Client *k = clients; k; k = k->next)
        if (k->mapped && !client_shown(k)) any = true;
    if (!any) return;
    XGrabServer(dpy);
    for (Client *k = clients; k; k = k->next)
        if (k->mapped && !client_shown(k)) unmap_client(k);
    XUngrabServer(dpy);
}

/* いまの画面を替える。消すほうは、アクティブなウィンドウを替えた後で unmap_gone がする */
static void set_desk_now(int desk)
{
    if (desk == desk_now) return;
    desk_now = desk;
    for (Client *k = clients; k; k = k->next) {
        if (!k->mapped || client_shown(k)) continue;
        drag_client_gone(k);
        window_menu_gone(k);
    }
    ewmh_desk();
}

/* c が隠れていれば、一緒に隠したものを、いまの画面に出す。別の画面にあれば、そちらに切り替える */
static void show_linked(const Client *c)
{
    if (c->hidden) {
        mark_linked(c);
        for (Client *k = clients; k; k = k->next) {
            if (!k->mark || k->unmanaged_type) continue;
            k->hidden = 0;
            if (k->desk >= 0) put_desk(k, desk_now);
        }
    } else if (!client_shown(c)) {
        set_desk_now(c->desk);
    }
    map_shown();
}

/* 一緒に出したり隠したりするもの (mark_linked) の状態がそろっていなければ、そろえる。c の親や種類が変わったときと、
   c が開いたときに呼ぶ。1 つでも画面に出ていれば、すべて出す。そうでなければ、隠していないものの画面に集める */
static void unite(const Client *c)
{
    const Client *to = NULL;
    mark_linked(c);
    for (const Client *k = clients; k; k = k->next) {
        if (!k->mark || k->unmanaged_type || k->hidden) continue;
        if (!to || (!client_shown(to) && client_shown(k))) to = k;
    }
    if (!to) return;
    for (Client *k = clients; k; k = k->next) {
        if (!k->mark || k->unmanaged_type) continue;
        const bool was = k->hidden;
        k->hidden = 0;
        put_desk(k, to->desk);
        if (!was || client_shown(k)) continue;  /* 出すものは、map_shown で書く */
        trap_errors();
        ewmh_state(k);
        untrap_errors();
    }
    map_shown();
}

/* DOCK などの種類は、隠さず、どの画面にも出す。ほかの種類に変わったら、いまの画面に置く */
static void settle_type(Client *c)
{
    if (c->unmanaged_type) c->hidden = 0;
    if (c->unmanaged_type) put_desk(c, -1);
    else if (c->was_unmanaged) put_desk(c, desk_now);
    c->was_unmanaged = c->unmanaged_type;
    map_shown();
}

/* a をアクティブにする。a を遮るモーダルなウィンドウがあれば、代わりにそれを前に出してアクティブにする。
   raise が真なら、その前に a を最前面に出す。push は settle_focus を参照 */
static void activate_or_modal(Client *a, bool raise, bool push)
{
    for (Client *k = clients; k; k = k->next) {
        k->visited = false;
        k->redirect = NULL;
    }
    /* 重なり順を替える前に、行き着く先を決める。互いに遮り合っていて、一度選んだウィンドウに戻ったら止める */
    Client *end = a;
    while (end) {
        end->visited = true;
        Client *m = modal_for(end);
        if (m == end || m->visited) break;
        end = end->redirect = m;
    }
    if (end) show_linked(end);  /* 隠したものや、別の画面のものをアクティブにするときは、画面に出す */
    if (raise) to_front(a);
    for (Client *k = a; k && k->redirect; k = k->redirect) to_front(k->redirect);
    activate(end, push);
    unmap_gone();  /* フォーカスを移してから消す。先に消すと、ポインターの下のアプリに入力が届くことがある */
}

/* 重なり順やモーダルが変わったので、アクティブなウィンドウを決め直す。アクティブにならずに開いたモーダルは、
   利用者がどれかのウィンドウを選ぶまで、そのままにする */
static void reactivate(bool push)
{
    if (!hushed || modal_for(active) == active) {
        activate_or_modal(active, false, push);
        return;
    }
    drag_check();
    restack();
    update_grabs();
    settle_focus(true);
}

/* c がモーダルとしてアクティブなウィンドウを遮っているか */
static bool blocks_active(Client *c)
{
    return active && blocks(c, active);
}

bool client_blocked(Client *c)
{
    return modal_for(c) != c;
}

void client_raise(Client *c)
{
    if (c->unmanaged_type) {
        to_front(c);
        restack();
        update_grabs();
    } else {
        activate_or_modal(c, true, true);
    }
}

/* c の子孫のうちまだ並べていないものと、c を、it の後ろに続ける */
static Client **put_family(Client *c, Client **list, int n, Client **it)
{
    c->mark = true;
    for (int i = 0; i < n; i++)
        if (!list[i]->mark && parent_of(list[i]) == c) it = put_family(list[i], list, n, it);
    *it = c;
    return &c->next;
}

/* 親より後ろにある子を、親のすぐ前に動かす */
static void order_families(void)
{
    int n = 0;
    for (Client *c = clients; c; c = c->next) n++;
    Client **list = malloc((n + 1) * sizeof *list);
    if (!list) return;
    n = 0;
    for (Client *c = clients; c; c = c->next) {
        parent_of(c);  /* 並べ替えている間に、親子の一覧を作り直さないようにする */
        c->mark = false;
        list[n++] = c;
    }
    Client **it = &clients;
    for (int i = 0; i < n; i++)
        if (!list[i]->mark) it = put_family(list[i], list, n, it);
    *it = NULL;
    free(list);
}

/* 一番後ろに下げる。親子のウィンドウは、重なり順を保ったまま一緒に下げる */
/* 一番後ろに下げる。アクティブなウィンドウが一緒に下がったときと、next が真のときは、次のウィンドウをアクティブにする */
void client_lower(Client *c, bool next)
{
    /* 親のないモーダルなウィンドウと、それに遮られるウィンドウは、離すと順送りが止まるので一緒に下げる */
    mark_linked(c);
    bool with_active = !active || active->mark;
    move_marked(false);
    activate_or_modal(with_active || next ? usable(clients) : active, false, false);
}

void client_raise_last(void)
{
    Client *last = NULL;
    for (Client *c = usable(clients); c; c = usable(c->next)) last = c;
    if (last) client_raise(last);
}

void client_lower_first(void)
{
    Client *c = usable(clients);
    if (c) client_lower(c, true);
}

static unsigned long last_hidden;

void client_hide(Client *c)
{
    if (c->unmanaged_type || c->hidden) return;
    mark_linked(c);
    bool with_active = !active || active->mark;
    c->hidden = ++last_hidden;  /* 選んだものを、アイコンの並びの先にする */
    for (Client *k = clients; k; k = k->next) {
        if (!k->mark || k->unmanaged_type || (k->hidden && k != c)) continue;
        if (k != c) k->hidden = ++last_hidden;
        if (!k->mapped) ewmh_state(k);  /* 別の画面にある */
        drag_client_gone(k);
        window_menu_gone(k);
    }
    /* 先にフォーカスを移す。隠すと、ポインターの下のアプリに入力が届くことがある */
    if (with_active) activate_or_modal(front_usable(), false, true);
    else {
        restack();
        update_grabs();
    }
    unmap_gone();
    clear_icons();
    session_changed();
}

void client_go_desk(int desk, bool bring)
{
    if (desk == desk_now) return;
    bring = bring && active && active->desk >= 0;  /* どの画面にも出ているものは、移さなくてよい */
    if (bring) {
        mark_linked(active);
        for (Client *k = clients; k; k = k->next)
            if (k->mark && !k->unmanaged_type) put_desk(k, desk);
    }
    set_desk_now(desk);
    map_shown();
    activate_or_modal(bring ? active : front_usable(), bring, true);  /* 移した先のウィンドウの後ろに残さない */
    session_changed();
}

void client_send_desk(Client *c, int desk)
{
    if (c->unmanaged_type || c->desk == desk) return;
    mark_linked(c);
    for (Client *k = clients; k; k = k->next) {
        if (!k->mark || k->unmanaged_type) continue;
        put_desk(k, desk);
        if (client_shown(k) || !k->mapped) continue;
        drag_client_gone(k);
        window_menu_gone(k);
    }
    map_shown();
    if (!active || !client_shown(active)) {
        activate_or_modal(front_usable(), false, true);
    } else {
        restack();
        update_grabs();
    }
    unmap_gone();
    session_changed();
}

void client_show_last(void)
{
    Client *last = NULL;
    for (Client *c = NULL; (c = client_hidden_after(c ? c->hidden : 0));) last = c;
    if (last) client_raise(last);
}

Client *client_hidden_after(unsigned long at)
{
    Client *first = NULL;
    for (Client *c = clients; c; c = c->next) {
        const Client *p = parent_of(c);
        if (c->hidden > at && !(p && p->hidden) && (!first || c->hidden < first->hidden)) first = c;
    }
    return first;
}

/* ICCCM の win_gravity に従い、アプリが求めた位置から枠の左上の位置を求める */
static void apply_gravity(const Client *c, int bw, int *x, int *y)
{
    Extents e = frame_extents(c);
    int g = c->hints.flags & PWinGravity ? c->hints.win_gravity : NorthWestGravity;
    int dw = e.l + e.r - 2 * bw, dh = e.t + e.b - 2 * bw;
    switch (g) {
    case NorthGravity: case CenterGravity: case SouthGravity: *x -= dw / 2; break;
    case NorthEastGravity: case EastGravity: case SouthEastGravity: *x -= dw; break;
    case StaticGravity: *x -= e.l - bw; break;
    }
    switch (g) {
    case WestGravity: case CenterGravity: case EastGravity: *y -= dh / 2; break;
    case SouthWestGravity: case SouthGravity: case SouthEastGravity: *y -= dh; break;
    case StaticGravity: *y -= e.t - bw; break;
    }
}

/* 新しいウィンドウの位置。SX-Window と同じく (47,25) から右下へ 32 ドットずつずらす */
static int step;

static void initial_place(const Client *c, bool cascade, int *x, int *y)
{
    Extents e = frame_extents(c);
    int fw = e.l + c->w + e.r, fh = e.t + c->h + e.b;
    Client *parent = parent_of(c);
    const Client *front = clients;
    while (front && !client_shown(front)) front = front->next;
    Rect m = front ? monitor_at(front->x + front->w / 2, front->y + front->h / 2) : monitor_at(0, 0);
    if (parent) {
        Extents pe = frame_extents(parent);
        *x = parent->x + (pe.l + parent->w + pe.r - fw) / 2;
        *y = parent->y + (pe.t + parent->h + pe.b - fh) / 2;
        m = monitor_at(parent->x + parent->w / 2, parent->y + parent->h / 2);
    } else if (!cascade && (c->dialog || c->unmanaged_type)) {
        *x = m.x + (m.w - fw) / 2;
        *y = m.y + (m.h - fh) / 2;
    } else {
        *x = m.x + (47 + 32 * step) * scale;
        *y = m.y + (25 + 32 * step) * scale;
        if (step && (*x + fw > m.x + m.w || *y + fh > m.y + m.h)) {
            step = 0;
            *x = m.x + 47 * scale;
            *y = m.y + 25 * scale;
        }
        step++;
    }
    if (*x + fw > m.x + m.w) *x = m.x + m.w - fw;
    if (*y + fh > m.y + m.h) *y = m.y + m.h - fh;
    if (*x < m.x) *x = m.x;
    if (*y < m.y) *y = m.y;
}

static void read_strut(Client *c);

static void refit(void);

static void panels_changed(void)
{
    refit();
    ewmh_geometry();
}

/* アプリが開く前に求めた状態と、再起動の前の状態を当てはめる */
static void restore_state(Client *c)
{
    int x = c->x, y = c->y, w = c->w, h = c->h;
    unsigned long n;
    bool max = false, full = false;
    long *p = get_prop(c->win, _NET_WM_STATE, XA_ATOM, &n);
    for (unsigned long i = 0; i < n; i++) {
        if ((Atom)p[i] == _NET_WM_STATE_MAXIMIZED_VERT || (Atom)p[i] == _NET_WM_STATE_MAXIMIZED_HORZ) max = true;
        if ((Atom)p[i] == _NET_WM_STATE_FULLSCREEN) full = true;
    }
    if (p) XFree(p);
    p = get_prop(c->win, _SXW_SAVED, XA_CARDINAL, &n);
    bool sane = p && (n == 13 || n == 18 || n == 19);  /* アプリも書けるので、範囲を確かめる */
    for (int i = 0; sane && i < (n >= 18 ? 17 : 13); i++) sane = (int)p[i] >= -2 * MAX_SIZE && (int)p[i] <= 2 * MAX_SIZE;
    if (sane && n >= 18) {  /* 再起動の前に広げていたモニターに広げ直す */
        c->home = (Rect){(int)p[13], (int)p[14], (int)p[15], (int)p[16]};
        c->home_name = (Atom)(uint32_t)p[17];
        c->homed = full || p[11];
    }
    /* 半分に広げていたことは、_NET_WM_STATE では分からない */
    if (max) client_set_maximized(c, sane && n == 19 && p[18] >= FILL_ALL && p[18] <= FILL_RIGHT ? (Fill)p[18] : FILL_ALL);
    if (full) client_set_fullscreen(c, true);
    c->homed = false;
    if (sane) {
        if (c->maximized) c->saved = (Rect){(int)p[0], (int)p[1], (int)p[2], (int)p[3]};
        if (c->fullscreen) c->normal = (Rect){(int)p[4], (int)p[5], (int)p[6], (int)p[7]};
        fit_limits(c, &c->saved.w, &c->saved.h);
        fit_limits(c, &c->normal.w, &c->normal.h);
        c->sdx = (int)p[8];
        c->sdy = (int)p[9];
        c->rehinted = p[10];
        c->sunmoved = p[12];
        if (c->fullscreen) c->normal_filled = p[11];
        if (c->maximized && !c->fullscreen && !p[11]) {  /* 最大化した後で動かしてあった */
            client_place(c, x, y, w, h);
            client_keep_reachable(c);
            c->filled = false;
            shrink_moved(c);  /* 倍率が変わると、枠の太さも変わる */
        }
    }
    if (p) XFree(p);
    XDeleteProperty(dpy, c->win, _SXW_SAVED);
}

/* _NET_WM_USER_TIME が 0 のウィンドウは、開いたときにアクティブにしない */
static bool declines_focus(const Client *c)
{
    unsigned long n;
    Window w = c->win;
    trap_errors();
    long *p = get_prop(w, _NET_WM_USER_TIME_WINDOW, XA_WINDOW, &n);
    if (p) {
        w = p[0];
        XFree(p);
    }
    p = get_prop(w, _NET_WM_USER_TIME, XA_CARDINAL, &n);
    bool zero = p && p[0] == 0;
    if (p) XFree(p);
    untrap_errors();
    return zero;
}

/* アクティブなウィンドウを変えずに開く。c は一番前に入れてある */
static void open_quietly(Client *c)
{
    Client *p = parent_of(c);
    bool over = blocks_active(c);
    if (!over && !p && active) p = top_parent(active);
    if (p == c) p = NULL;  /* アクティブなウィンドウの親が後から開いた */
    if (!over && p) {
        bool child = parent_of(c) == p;
        unlink_client(c);
        Client **at = &clients;
        while (*at && *at != p) at = &(*at)->next;
        if (!child && *at) at = &(*at)->next;  /* 親なら前、そうでなければ後ろに入れる */
        c->next = *at;
        *at = c;
    }
    if (over) hushed = true;
    drag_check();
    restack();
    update_grabs();
    frame_draw(c);
    settle_focus(over);  /* 遮られたウィンドウに入力させない */
}

/* アプリのウィンドウに加えた変更を元に戻し、root の (x, y) に置いて、枠を消す */
static void let_go(Client *c, int x, int y)
{
    XSelectInput(dpy, c->win, NoEventMask);
    XSetWindowBorderWidth(dpy, c->win, c->old_border);
    XReparentWindow(dpy, c->win, root, x, y);
    XRemoveFromSaveSet(dpy, c->win);
    XDeleteProperty(dpy, c->win, _NET_FRAME_EXTENTS);
    XDestroyWindow(dpy, c->frame);
}

/* アプリが表示中のウィンドウを別の親へ移したか。移すと、UnmapNotify の後に ReparentNotify が届く。合成のイベントも
   あるので、サーバーに聞く */
bool client_moved_away(const Client *c)
{
    Window r, parent = None, *kids = NULL;
    unsigned int n;
    trap_errors();
    if (!XQueryTree(dpy, c->win, &r, &parent, &kids, &n)) parent = None;
    untrap_errors();
    if (kids) XFree(kids);
    return parent != c->frame;
}

/* 別の親へ移ったか、消えたウィンドウの後始末。消えていれば、どれもエラーになるだけ */
static void forget_window(Client *c)
{
    XSelectInput(dpy, c->win, NoEventMask);
    XRemoveFromSaveSet(dpy, c->win);
    XSetWindowBorderWidth(dpy, c->win, c->old_border);
    XDeleteProperty(dpy, c->win, WM_STATE);
    XDeleteProperty(dpy, c->win, _NET_FRAME_EXTENTS);
    XDestroyWindow(dpy, c->frame);
}

/* 登録してある位置に戻すウィンドウか。プロセスのファイルを調べるのに待たされることがあるので、サーバーをグラブする前に
   呼ぶ */
static bool claim(Window w, Place *p)
{
    XWindowAttributes a;
    Client look = {.win = w};
    trap_errors();
    bool ok = XGetWindowAttributes(dpy, w, &a) && !a.override_redirect && a.class != InputOnly && !client_by_window(w);
    if (ok) read_type(&look);
    ok = ok && !look.unmanaged_type && !look.dialog && !look.transient_for && session_claim(w, p);
    untrap_errors();
    return ok;
}

/* サーバーをグラブして呼ぶ。back があれば、その位置に置く */
/* 新しく開く c を、一緒に出したり隠したりするもの (mark_linked) にそろえる。すべて隠れていて、c がアクティブになろうと
   しないなら、c も隠す。別の画面にあれば、c もそこに置く */
static void join_linked(Client *c)
{
    const Client *other = NULL;
    bool out = false;
    if (c->unmanaged_type) return;
    mark_linked(c);
    for (const Client *k = clients; k; k = k->next) {
        if (k == c || !k->mark || k->unmanaged_type) continue;
        other = k;
        if (!k->hidden) out = true;
    }
    if (!other) return;
    const bool hide = !out && (c->hidden || declines_focus(c));
    if (hide && !c->hidden) c->hidden = ++last_hidden;
    if (hide) put_desk(c, other->desk);
    if (hide) return;
    c->hidden = out ? ++last_hidden : 0;  /* 出ているものがあれば、c の画面ではなく、そちらに合わせる */
    if (!out) put_desk(c, desk_now);
    unite(c);
}

/* 前のウィンドウマネージャが、隠したと記録しているか */
static bool was_hidden(Window w)
{
    unsigned long n;
    long *p = get_prop(w, _NET_WM_STATE, XA_ATOM, &n);
    bool hidden = false;
    for (unsigned long i = 0; i < n; i++)
        if ((Atom)p[i] == _NET_WM_STATE_HIDDEN) hidden = true;
    if (p) XFree(p);
    return hidden;
}

static void manage(Window w, bool existing, const Place *back)
{
    XWindowAttributes a;
    trap_errors();
    Status ok = XGetWindowAttributes(dpy, w, &a);
    if (untrap_errors() || !ok || a.override_redirect || client_by_window(w)) return;
    if (a.class == InputOnly) {  /* 見えないウィンドウには枠を付けない */
        trap_errors();
        if (!existing) XMapWindow(dpy, w);
        untrap_errors();
        return;
    }
    bool iconic = false;
    if (existing && a.map_state != IsViewable) {
        unsigned long n;
        long *st = get_prop(w, WM_STATE, WM_STATE, &n);
        iconic = st && st[0] == IconicState;
        if (st) XFree(st);
        if (!iconic) return;
    }
    Client *c = calloc(1, sizeof *c);
    if (!c) return;
    trap_errors();
    c->serial = ++last_serial;
    c->win = w;
    XSelectInput(dpy, w, PropertyChangeMask | StructureNotifyMask | FocusChangeMask);  /* 読んでいる間の変更も受け取る */
    c->w = a.width;
    c->h = a.height;
    c->old_border = a.border_width;
    read_title(c);
    read_hints(c);
    read_protocols(c);
    read_wm_hints(c);
    read_type(c);
    if (!existing) {
        XWMHints *h = XGetWMHints(dpy, w);
        iconic = h && h->flags & StateHint && h->initial_state == IconicState;
        if (h) XFree(h);
    }
    c->was_unmanaged = c->unmanaged_type;
    c->desk = c->unmanaged_type ? -1 : back ? back->desk : ewmh_wanted_desk(w, desk_now);
    /* 再起動の前に別の画面にあったものも IconicState になっている */
    if (iconic && !c->unmanaged_type && (!existing || c->desk < 0 || c->desk == desk_now || was_hidden(w)))
        c->hidden = ++last_hidden;
    c->type = choose_type(c);
    Extents e = frame_extents(c);
    int ox = 0, oy = 0;
    if (existing) {
        c->x = a.x + a.border_width - e.l;  /* 中身の位置を変えない */
        c->y = a.y + a.border_width - e.t;
        ox = c->x, oy = c->y;
        if (c->y < 0 && !app_places(c)) c->y = 0;  /* タイトルバーが見えるように下げる */
        fit_limits(c, &c->w, &c->h);
    } else {
        client_constrain(c, 0, &c->w, &c->h);
        if (app_places(c) || c->hints.flags & USPosition || (c->hints.flags & PPosition && (a.x || a.y))) {
            c->x = a.x;
            c->y = a.y;
            apply_gravity(c, a.border_width, &c->x, &c->y);
        } else {
            initial_place(c, false, &c->x, &c->y);
        }
        if (back) {
            c->x = back->r.x;
            c->y = back->r.y;
            if (!c->fixed) c->w = back->r.w, c->h = back->r.h;
            client_constrain(c, 0, &c->w, &c->h);
        }
    }

    XSetWindowAttributes sa = {
        .background_pixmap = None,
        .border_pixel = 0,
        .override_redirect = True,
        .cursor = cursor_arrow,
        .event_mask = SubstructureRedirectMask | SubstructureNotifyMask | ButtonPressMask | ButtonReleaseMask |
                      ButtonMotionMask | LeaveWindowMask | ExposureMask,
    };
    c->frame = XCreateWindow(dpy, root, c->x, c->y, e.l + c->w + e.r, e.t + c->h + e.b, 0, CopyFromParent,
                             InputOutput, CopyFromParent,
                             CWBackPixmap | CWBorderPixel | CWOverrideRedirect | CWCursor | CWEventMask, &sa);
    XAddToSaveSet(dpy, w);
    XSetWindowBorderWidth(dpy, w, 0);
    if (a.map_state != IsUnmapped) c->ignore_unmap++;  /* 親を替えると UnmapNotify が届く */
    XReparentWindow(dpy, w, c->frame, e.l, e.t);
    int bx, by, cx, cy, shaped = 0, clip;
    unsigned int bw, bh, cw, ch;
    XShapeSelectInput(dpy, w, ShapeNotifyMask);
    XShapeQueryExtents(dpy, w, &shaped, &bx, &by, &bw, &bh, &clip, &cx, &cy, &cw, &ch);
    c->shaped = shaped;
    c->next = clients;
    clients = c;
    families_stale = circles_stale = true;
    client_place(c, c->x, c->y, c->w, c->h);
    set_extents(c);
    read_strut(c);
    restore_state(c);
    if (back) client_set_maximized(c, back->maximized);  /* 最大化して開くアプリも、登録したときの状態にする */
    const bool gone = untrap_errors();  /* 次の行は、ほかのウィンドウも変える。それが消えていても、c が消えたことにはしない */
    if (!existing) join_linked(c);
    trap_errors();
    ewmh_client_desk(c);
    ewmh_state(c);
    ewmh_actions(c);
    c->mapped = client_shown(c);
    if (!c->mapped) {
        unmap_client(c);
    } else {
        XMapWindow(dpy, w);
        set_state(c, NormalState);
        XMapWindow(dpy, c->frame);
    }
    if (untrap_errors() || gone) {  /* 途中で消えた */
        unlink_client(c);
        trap_errors();
        let_go(c, c->x + e.l - c->old_border, c->y + e.t - c->old_border);  /* 残っていれば、元に戻す */
        XDeleteProperty(dpy, w, WM_STATE);
        untrap_errors();
        free(c->title);
        free(c);
        return;
    }
    if (c->strut[0] || c->strut[1] || c->strut[2] || c->strut[3]) panels_changed();
    if (!app_places(c) && !c->fullscreen && !c->maximized) client_keep_reachable(c);
    if (existing) {
        if (!c->fullscreen && !c->maximized) {  /* 動かした分は、終了するときに戻す */
            c->dx = c->x - ox;
            c->dy = c->y - oy;
            c->unmoved = true;
        }
        to_front(c);  /* 後ろのものから順に管理する。アクティブにするのは client_adopted で */
        return;
    }
    order_families();  /* 前からあった子の親が、後から開くことがある */
    if (!client_shown(c)) {
        restack();
        update_grabs();
        clear_icons();
        return;
    }
    if (!c->unmanaged_type && declines_focus(c)) open_quietly(c);
    else client_raise(c);
}

/* サーバーをグラブするのは、親を確かめてから替えるまでの間に、アプリが別の親へ移すことがあるため。existing のときは、
   呼ぶ側がグラブしておく */
void client_manage(Window w, bool existing)
{
    if (existing) {
        manage(w, true, NULL);
        return;
    }
    Window r, parent = None, *kids = NULL;
    unsigned int n;
    Place place;
    const bool back = claim(w, &place);
    XGrabServer(dpy);
    trap_errors();
    if (!XQueryTree(dpy, w, &r, &parent, &kids, &n)) parent = None;
    if (kids) XFree(kids);
    if (parent != root) XMapWindow(dpy, w);  /* すでに別の親へ移っている。開く要求だけを代わりに果たす */
    untrap_errors();
    if (parent == root) manage(w, false, back ? &place : NULL);
    XUngrabServer(dpy);
}

/* 起動する前から開いていたウィンドウをすべて管理した後で、アクティブにするものを決める。focus は、起動したときに
   フォーカスを持っていたウィンドウ */
void client_adopted(Window focus)
{
    circles_stale = true;  /* 開いた順を直した */
    order_families();
    Client *c = holder_of(focus);
    if (c && c->unmanaged_type) c = NULL;
    for (const Client *k = clients; k; k = k->next) unite(k);
    activate_or_modal(c ? c : front_usable(), false, true);
    if (!c || active != c || focus == c->win || mute()) return;
    trap_errors();
    XSetInputFocus(dpy, focus, RevertToParent, server_time());  /* 中の入力欄に戻す */
    untrap_errors();
}

/* 枠を外す。withdrawn が真なら、アプリがウィンドウを隠した。偽なら、消えたか、別の親へ移った */
void client_unmanage(Client *c, bool withdrawn)
{
    drag_client_gone(c);
    window_menu_gone(c);
    keys_client_gone(c);
    bool was_active = c == active;
    if (blocks_active(c)) hushed = false;  /* ほかにも遮っているウィンドウが残っていれば、それをアクティブにする */
    bool panel = c->strut[0] || c->strut[1] || c->strut[2] || c->strut[3];
    if (was_active) active = NULL;
    if (c == focused) focused = NULL;
    unlink_client(c);
    order_families();  /* 循環していた親子が、親子として扱われるようになることがある */
    XGrabServer(dpy);  /* 親を確かめてから替えるまでの間に、アプリが別の親へ移すことがある */
    if (withdrawn && client_moved_away(c)) withdrawn = false;
    trap_errors();
    if (withdrawn) {
        XUnmapWindow(dpy, c->win);  /* 合成の UnmapNotify だけが届いたときは、まだ表示されている */
        if (c->maximized || c->fullscreen) {  /* 開き直したとき、元の大きさから始められるようにする */
            Rect r = c->maximized ? c->saved : c->normal;
            c->maximized = FILL_NONE;
            c->fullscreen = false;
            c->type = choose_type(c);
            if (c->rehinted) client_constrain(c, 0, &r.w, &r.h);
            c->x = r.x, c->y = r.y;
            XResizeWindow(dpy, c->win, r.w, r.h);
        }
        /* もう一度開いたとき、win_gravity に従って同じ位置になるように戻す */
        int gx = 0, gy = 0;
        apply_gravity(c, c->old_border, &gx, &gy);
        set_state(c, WithdrawnState);
        XDeleteProperty(dpy, c->win, _NET_WM_STATE);
        XDeleteProperty(dpy, c->win, _NET_WM_ALLOWED_ACTIONS);
        XDeleteProperty(dpy, c->win, _NET_WM_DESKTOP);
        let_go(c, c->x - gx, c->y - gy);
    } else {
        forget_window(c);
    }
    untrap_errors();
    XUngrabServer(dpy);
    free(c->title);
    free(c);
    if (was_active) {
        activate_or_modal(front_usable(), false, true);
    } else if (active && modal_for(active) != active) {
        reactivate(false);
    } else {
        restack();  /* パネルが閉じると、残った子の前後が変わる */
        update_grabs();
        settle_focus(false);
    }
    ewmh_lists();
    if (panel) panels_changed();
}

/* 終了するとき、すべてのウィンドウを表示したまま root に戻す。重なり順は後ろから戻して保つ。サーバーをグラブして呼ぶ */
void client_release_all(bool restarting)
{
    Window focus;
    int revert;
    XGetInputFocus(dpy, &focus, &revert);
    active = focused = NULL;
    rank_all();
    for (Client *k = clients; k; k = k->next) k->last_layer = k->rank;  /* 親を先に外すと変わってしまう */
    while (clients) {
        Client *c = NULL;
        for (int l = LAYER_DESKTOP; !c; l++)
            for (Client *k = clients; k; k = k->next)
                if (k->last_layer == l) c = k;
        Extents e = frame_extents(c);
        bool away = client_moved_away(c);
        unlink_client(c);
        trap_errors();
        if (restarting && (c->maximized || c->fullscreen) && !away) {
            long v[19] = {c->saved.x, c->saved.y, c->saved.w, c->saved.h, c->normal.x, c->normal.y, c->normal.w, c->normal.h,
                          c->sdx, c->sdy, c->rehinted,
                          c->fullscreen ? c->normal_filled : c->filled, c->sunmoved,
                          c->home.x, c->home.y, c->home.w, c->home.h, (long)c->home_name, c->maximized};
            XChangeProperty(dpy, c->win, _SXW_SAVED, XA_CARDINAL, 32, PropModeReplace, (unsigned char *)v, 19);
        }
        if (!c->mapped && !restarting && !away) {  /* 次のウィンドウマネージャがなくても、見えるようにする */
            c->hidden = 0;
            set_state(c, NormalState);
            ewmh_state(c);
            XMapWindow(dpy, c->win);
        }
        if (away) forget_window(c);
        else let_go(c, c->x - c->dx + e.l - c->old_border, c->y - c->dy + e.t - c->old_border);
        untrap_errors();
        free(c->title);
        free(c);
    }
    /* 親を替えると、フォーカスが外れる。次のウィンドウマネージャに引き継げるように戻す */
    trap_errors();
    if (focus == None || focus == root || focus == no_focus) focus = PointerRoot;
    XSetInputFocus(dpy, focus, RevertToPointerRoot, CurrentTime);
    if (untrap_errors()) XSetInputFocus(dpy, PointerRoot, RevertToPointerRoot, CurrentTime);
}

static Rect frame_rect(const Client *c)
{
    Extents e = frame_extents(c);
    return (Rect){c->x, c->y, e.l + c->w + e.r, e.t + c->h + e.b};
}

static Rect own_monitor(const Client *c)
{
    /* 広げたウィンドウが画面より大きいと、中央が隣のモニターに入ることがあるので、広げた先のモニターで決める。
       モニターの大きさや並びが変わっても、同じ名前のものがあれば移さない */
    Rect m;
    if (c->homed || c->fullscreen || (c->maximized && c->filled))
        return monitor_named(c->home_name, &m) ? m : monitor_at(c->home.x + c->home.w / 2, c->home.y + c->home.h / 2);
    Rect r = frame_rect(c);
    return monitor_at(r.x + r.w / 2, r.y + r.h / 2);
}

/* 広げてあるものは、広げる前の位置を登録する。開き直すときは、枠の中央のあるモニターに広げるので、いまほかの
   モニターにあれば、そのモニターの同じところに移し、収まる大きさにする */
Rect client_saved_place(const Client *c)
{
    Rect r = c->maximized ? c->saved : c->fullscreen ? c->normal : (Rect){c->x, c->y, c->w, c->h};
    if (!c->maximized) return r;
    Client normal = *c;  /* 全画面表示の間は、枠がない */
    normal.fullscreen = false;
    normal.type = choose_type(&normal);
    const Extents e = frame_extents(&normal);
    const int ew = e.l + e.r, eh = e.t + e.b;
    const Rect to = own_monitor(c), from = monitor_at(r.x + (r.w + ew) / 2, r.y + (r.h + eh) / 2);
    if (!memcmp(&from, &to, sizeof to)) return r;
    if (r.w > to.w - ew) r.w = to.w > ew ? to.w - ew : 1;
    if (r.h > to.h - eh) r.h = to.h > eh ? to.h - eh : 1;
    r.x += to.x - from.x;
    r.y += to.y - from.y;
    if (r.x > to.x + to.w - r.w - ew) r.x = to.x + to.w - r.w - ew;
    if (r.y > to.y + to.h - r.h - eh) r.y = to.y + to.h - r.h - eh;
    if (r.x < to.x) r.x = to.x;
    if (r.y < to.y) r.y = to.y;
    return r;
}

/* m から、パネル (_NET_WM_STRUT_PARTIAL) の分を除いた領域 */
Rect work_area(Rect m)
{
    const int left = conf.beside ? desktop_launcher_right(m) : m.x;
    int l = left, t = m.y, r = m.x + m.w, b = m.y + m.h;
    for (const Client *c = clients; c; c = c->next) {
        const long *s = c->strut;
        bool row = s[4] < m.y + m.h && s[5] >= m.y, row2 = s[6] < m.y + m.h && s[7] >= m.y;
        bool col = s[8] < m.x + m.w && s[9] >= m.x, col2 = s[10] < m.x + m.w && s[11] >= m.x;
        long right = screen_w - s[1], bottom = screen_h - s[3];
        /* モニターの 3/4 より多く取る指定は無視する */
        if (row && s[0] > l && s[0] <= m.x + m.w * 3 / 4) l = s[0];
        if (row2 && s[1] > 0 && right < r && right >= m.x + m.w / 4) r = right;
        if (col && s[2] > t && s[2] <= m.y + m.h * 3 / 4) t = s[2];
        if (col2 && s[3] > 0 && bottom < b && bottom >= m.y + m.h / 4) b = bottom;
    }
#ifdef SXW_WAYLAND
    wayland_clip(m, &l, &t, &r, &b);
#endif
    if (r - l < m.w / 4 || b - t < m.h / 4) return (Rect){left, m.y, m.x + m.w - left, m.h};  /* 合わせると狭すぎるとき */
    return (Rect){l, t, r - l, b - t};
}

static void read_strut(Client *c)
{
    unsigned long n;
    long *p = get_prop(c->win, _NET_WM_STRUT_PARTIAL, XA_CARDINAL, &n);
    unsigned long want = 12;
    if (!p || n < want) {
        if (p) XFree(p);
        p = get_prop(c->win, _NET_WM_STRUT, XA_CARDINAL, &n);
        want = 4;
    }
    for (int i = 0; i < 12; i++) c->strut[i] = i >= 4 && i % 2 ? MAX_SIZE * 2 : 0;
    for (unsigned long i = 0; p && n >= want && i < want; i++)
        if (p[i] >= 0 && p[i] <= MAX_SIZE * 2) c->strut[i] = p[i];
    if (p) XFree(p);
}

/* 最大化したときの大きさと、置く範囲。刻みと縦横比は無視する */
/* home は、広げる先のモニター */
static Rect fill_size(Client *c, Fill how, Rect home, int *w, int *h)
{
    Extents e = frame_extents(c);
    Rect m = work_area(home);
    *w = (how == FILL_LEFT ? m.w / 2 : how == FILL_RIGHT ? m.w - m.w / 2 : m.w) - e.l - e.r;
    *h = m.h - e.t - e.b;
    fit_limits(c, w, h);
    return m;
}

/* home に広げたときの、枠全体の位置と大きさ */
Rect client_fill_rect(Client *c, Fill how, Rect home)
{
    int w, h;
    const Rect m = fill_size(c, how, home, &w, &h);
    const Extents e = frame_extents(c);
    const int fw = e.l + w + e.r;
    int x = m.x;
    if (how == FILL_RIGHT && fw < m.w) x = m.x + m.w - fw;  /* 最小や最大の大きさがあっても、右端にそろえる。範囲より広ければ、最大化と同じく左に合わせる */
    desktop_clear_launcher(fw, &x, m.y);  /* 最大サイズが小さいと、アイコンの後ろに隠れる */
    return (Rect){x, m.y, fw, e.t + h + e.b};
}

/* 全画面表示と最大化の大きさを当てはめる */
static void fill_screen(Client *c, Rect home)
{
    c->home = home;
    Rect named;  /* ミラー表示では、同じところに 2 つある。前と同じほうの名前を残す */
    if (!monitor_named(c->home_name, &named) || memcmp(&named, &home, sizeof home)) c->home_name = monitor_name(home);
    if (c->fullscreen) {
        client_place(c, home.x, home.y, home.w, home.h);
        return;
    }
    const Rect r = client_fill_rect(c, c->maximized, home);
    const Extents e = frame_extents(c);
    client_place(c, r.x, r.y, r.w - e.l - e.r, r.h - e.t - e.b);
    c->filled = true;
}

/* ふつうの大きさに戻す。その間にヒントやモニターが変わっていることがある */
static void place_back(Client *c, Rect r)
{
    if (c->rehinted) client_constrain(c, 0, &r.w, &r.h);  /* 広げている間にヒントが変わった */
    client_place(c, r.x, r.y, r.w, r.h);
    if (!c->maximized && !c->fullscreen) {
        c->dx = c->sdx;
        c->dy = c->sdy;
        c->unmoved = c->sunmoved;
    }
    client_keep_reachable(c);
}

/* 元に戻すときのために、終了するときの位置を覚えておく */
static void remember_origin(Client *c)
{
    c->sdx = c->dx;
    c->sdy = c->dy;
    c->sunmoved = c->unmoved;
    c->rehinted = false;
}

void client_set_maximized(Client *c, Fill how)
{
    if (c->maximized != how) client_fill(c, how, NULL);
}

void client_fill(Client *c, Fill how, const Rect *home)
{
    if (c->unmanaged_type || (how && c->fixed)) return;
    const Fill was = c->maximized;
    if (how == was && (!how || c->fullscreen || (c->filled && (!home || !memcmp(home, &c->home, sizeof *home))))) return;
    drag_client_gone(c);
    if (how && !was && !c->fullscreen) remember_origin(c);
    const Rect to = home ? *home : own_monitor(c);  /* maximized を替える前に決める。前に広げた先は、もう関係ない */
    c->maximized = how;
    if (c->fullscreen) {  /* 全画面表示をやめたときに当てはめる */
        if (!how) c->normal = c->saved;
        else if (!was) c->saved = c->normal;
        if (how) c->normal_filled = true;
        session_changed();  /* 大きさは変わらないが、登録する内容は変わる */
    } else if (how) {
        if (!was) c->saved = (Rect){c->x, c->y, c->w, c->h};
        fill_screen(c, to);
    } else {
        place_back(c, c->saved);
    }
    ewmh_state(c);
}

/* 広げてから動かしたもの。画面より大きいと、サイズ変更ボタンが外に残る */
static void shrink_moved(Client *c)
{
    int w, h;
    if (!c->maximized) return;
    const Rect m = fill_size(c, c->maximized, own_monitor(c), &w, &h);
    if (w >= c->w && h >= c->h) return;
    if (w > c->w) w = c->w;
    if (h > c->h) h = c->h;
    /* 枠の右下まで、モニターに入れる */
    const Extents e = frame_extents(c);
    int x = c->x, y = c->y;
    if (x > m.x + m.w - e.l - w - e.r) x = m.x + m.w - e.l - w - e.r;
    if (y > m.y + m.h - e.t - h - e.b) y = m.y + m.h - e.t - h - e.b;
    client_place(c, x < m.x ? m.x : x, y < m.y ? m.y : y, w, h);
}

void client_set_fullscreen(Client *c, bool on)
{
    if (c->fullscreen == on || c->unmanaged_type) return;
    drag_client_gone(c);
    if (on) c->normal = (Rect){c->x, c->y, c->w, c->h}, c->normal_filled = c->filled;
    if (on && !c->maximized) remember_origin(c);
    const Rect home = own_monitor(c);  /* 枠を替えると、中心がずれて隣のモニターになることがある */
    c->fullscreen = on;
    c->type = choose_type(c);
    if (on || (c->maximized && c->normal_filled)) {
        fill_screen(c, home);  /* 最大化に戻すときも、いま見えているモニターに合わせる */
    } else {
        place_back(c, c->normal);
        c->filled = false;
        shrink_moved(c);  /* 全画面表示の間に、モニターが小さくなった */
        client_keep_reachable(c);
    }
    set_extents(c);
    ewmh_state(c);
    restack();
}

void client_set_modal(Client *c, bool on)
{
    if (c->modal == on) return;
    if (!on && blocks_active(c)) hushed = false;
    c->modal = on;
    circles_stale = true;
    unite(c);
    ewmh_state(c);
    if (active) {
        reactivate(false);
    } else {
        restack();
        update_grabs();
    }
}

/* 画面全体に広げたウィンドウの大きさと、ほかのウィンドウの位置を、いまのモニターとパネルに合わせる */
static void refit(void)
{
    for (Client *c = clients; c; c = c->next) {
        Rect old = {c->x, c->y, c->w, c->h};
        if (c->fullscreen || (c->maximized && c->filled)) fill_screen(c, own_monitor(c));
        else if (!app_places(c)) {
            shrink_moved(c);
            client_keep_reachable(c);
        }
        /* 操作しているウィンドウが変わったときだけ取り消す。押したときの位置と大きさは、もう使えない */
        if (c->x != old.x || c->y != old.y || c->w != old.w || c->h != old.h) drag_client_gone(c);
    }
}

void client_screen_changed(void)
{
    drag_cancel();
    refit();
    restack();  /* 置き直した背景のアイコンが、背景のウィンドウの下に入らないように */
}

/* 同じ接続に、管理しているほかのウィンドウがあるか */
bool client_has_siblings(const Client *c)
{
    for (const Client *k = clients; k; k = k->next)
        if (k != c && same_client(dpy, k->win, c->win)) return true;
    return false;
}

/* まだ開いていないウィンドウに付く枠の幅を、アプリに知らせる */
void client_guess_extents(Window w)
{
    Client *c = client_by_window(w), tmp = {.win = w};
    trap_errors();
    if (!c) {
        c = &tmp;
        read_hints(c);
        read_type(c);
        c->type = choose_type(c);
    }
    set_extents(c);
    untrap_errors();
}

/* when は、求められた操作の時刻 */
void client_close(Client *c, Time when)
{
    if (!c->delete_window) {
        /* 同じ接続のほかのウィンドウも閉じてしまうときは、3 秒以内にもう一度求められるまで待つ */
        Time now = server_time();
        if (client_has_siblings(c) && (!c->asked || (uint32_t)(now - c->asked) > 3000)) {
            c->asked = now;
            XBell(dpy, 0);
            return;
        }
        trap_errors();
        XKillClient(dpy, c->win);
        untrap_errors();
        return;
    }
    XEvent ev = {.xclient = {.type = ClientMessage, .window = c->win, .message_type = WM_PROTOCOLS, .format = 32}};
    ev.xclient.data.l[0] = WM_DELETE_WINDOW;
    ev.xclient.data.l[1] = when;
    XSendEvent(dpy, c->win, False, NoEventMask, &ev);
}

void client_close_all(void)
{
    /* client_close は一覧を変えない。実際に消えるのは、アプリが閉じた後 */
    for (Client *c = clients; c; c = c->next) {
        if (c->unmanaged_type) continue;
        if (c->delete_window) {
            client_close(c, last_time);
            continue;
        }
        /* 対応していないウィンドウは、接続ごとに 1 回だけ切る。同じ接続に、閉じるよう求められる書類があれば残す */
        bool spare = false, first = true, before = true;
        for (const Client *k = clients; k; k = k->next) {
            if (k == c) {
                before = false;
                continue;
            }
            if (!same_client(dpy, k->win, c->win)) continue;
            if (k->delete_window || k->unmanaged_type) spare = true;
            else if (before) first = false;
        }
        if (spare || !first) continue;
        trap_errors();
        XKillClient(dpy, c->win);
        untrap_errors();
    }
}

/* c を dx、dy だけ動かしたとき、子孫も一緒に動かす。center のときは、c の大きさも変わったので、子を開いたときと同じく親の中央に
   置く。孫は、その子と一緒に動かす。先に全部の移動量を決める */
static void move_family(const Client *c, int dx, int dy, bool center)
{
    for (Client *k = clients; k; k = k->next) {
        if (!descends(k, c)) continue;
        k->mx = dx;
        k->my = dy;
        if (!center) continue;
        const Client *child = k;
        while (parent_of(child) != c) child = parent_of(child);
        Client normal = *child;
        if (child->maximized || child->fullscreen) {
            Rect r = child->maximized ? child->saved : child->normal;
            normal.x = r.x;
            normal.y = r.y;
            normal.w = r.w;
            normal.h = r.h;
            normal.fullscreen = false;  /* 全画面表示の間は、枠がない */
            normal.type = choose_type(&normal);
        }
        int x, y;
        initial_place(&normal, true, &x, &y);
        k->mx = x - normal.x;
        k->my = y - normal.y;
    }
    for (Client *k = clients; k; k = k->next) {
        if (!descends(k, c) || app_places(k)) continue;  /* 通知などは、アプリが決めた位置から動かさない */
        if (k->maximized || k->fullscreen) {  /* 元に戻したときに親に付いてくるようにする */
            k->saved.x += k->mx;
            k->saved.y += k->my;
            k->normal.x += k->mx;
            k->normal.y += k->my;
            k->sdx = k->sdy = 0;
        } else {
            client_place(k, k->x + k->mx, k->y + k->my, k->w, k->h);
            client_keep_reachable(k);
        }
    }
}

void client_arrange(void)
{
    int n = 0;
    for (Client *c = clients; c; c = c->next) n++;
    Client **list = malloc((n + 1) * sizeof *list);
    if (!list) return;
    n = 0;
    for (Client *c = clients; c; c = c->next)
        if (!c->unmanaged_type && !c->fullscreen && client_shown(c) && !parent_of(c)) list[n++] = c;
    step = 0;
    while (n--) {
        Client *c = list[n];
        bool center = c->maximized;  /* 広げた親の上では、子がどちらの大きさに合わせて置かれたか分からない */
        int w = c->w, h = c->h;
        if (c->maximized) {
            c->maximized = FILL_NONE;
            w = c->saved.w;
            h = c->saved.h;
            if (c->rehinted) client_constrain(c, 0, &w, &h);  /* 広げている間にヒントが変わった */
            c->rehinted = false;
            ewmh_state(c);
        }
        /* 置く位置は戻した後の大きさで決める。client_place には今の大きさとの違いを渡す */
        int ow = c->w, oh = c->h, x, y;
        c->w = w;
        c->h = h;
        initial_place(c, true, &x, &y);
        c->w = ow;
        c->h = oh;
        int dx = x - c->x, dy = y - c->y;
        client_place(c, x, y, w, h);
        move_family(c, dx, dy, center);
    }
    free(list);
}

/* 全部で n 個のうち i 番目を置くマス。m の長いほうの辺を、n の平方根を切り上げた数の列に分け、余りは後ろの列に入れる */
static Rect tile_cell(Rect m, int i, int n)
{
    int cols = 1, col = 0;
    while (cols * cols < n) cols++;
    int rows = n / cols;
    const int extra = n % cols;
    while (i >= rows) {
        i -= rows;
        col++;
        rows = n / cols + (col >= cols - extra);
    }
    if (m.w >= m.h) {
        const int x = m.w * col / cols, y = m.h * i / rows;
        return (Rect){m.x + x, m.y + y, m.w * (col + 1) / cols - x, m.h * (i + 1) / rows - y};
    }
    const int x = m.w * i / rows, y = m.h * col / cols;
    return (Rect){m.x + x, m.y + y, m.w * (i + 1) / rows - x, m.h * (col + 1) / cols - y};
}

void client_tile(void)
{
    int n = 0;
    for (Client *c = clients; c; c = c->next) n++;
    struct { Client *c; Rect m; } *list = malloc((n + 1) * sizeof *list);
    if (!list) return;
    n = 0;
    for (Client *c = clients; c; c = c->next)
        if (!c->unmanaged_type && !c->fullscreen && !c->fixed && client_shown(c) && !parent_of(c)) {
            list[n].c = c;
            list[n++].m = own_monitor(c);
        }
    for (int i = 0; i < n; i++) {
        Client *c = list[i].c;
        int at = 0, all = 0;  /* 同じモニターの中での順番と数 */
        for (int k = 0; k < n; k++) {
            if (memcmp(&list[k].m, &list[i].m, sizeof list[i].m)) continue;
            if (k < i) at++;
            all++;
        }
        const Rect r = tile_cell(work_area(list[i].m), at, all);
        if (c->maximized) {
            c->maximized = FILL_NONE;
            c->rehinted = false;
            ewmh_state(c);
        }
        const Extents e = frame_extents(c);
        int w = r.w - e.l - e.r, h = r.h - e.t - e.b;
        fit_limits(c, &w, &h);
        client_place(c, r.x, r.y, w, h);
        client_keep_reachable(c);
        move_family(c, 0, 0, true);
    }
    free(list);
}

/* アプリの都合で大きさが w、h に変わるとき、win_gravity の示す側が動かないように位置を直す */
static void keep_gravity(const Client *c, int w, int h, int *x, int *y)
{
    int g = c->hints.flags & PWinGravity ? c->hints.win_gravity : NorthWestGravity;
    if (g == NorthEastGravity || g == EastGravity || g == SouthEastGravity) *x -= w - c->w;
    if (g == NorthGravity || g == CenterGravity || g == SouthGravity) *x -= w / 2 - c->w / 2;  /* 1 画素ずつ変えても、ずれがたまらない */
    if (g == SouthWestGravity || g == SouthGravity || g == SouthEastGravity) *y -= h - c->h;
    if (g == WestGravity || g == CenterGravity || g == EastGravity) *y -= h / 2 - c->h / 2;
}

void client_configure_request(XConfigureRequestEvent *e)
{
    Client *c = client_by_window(e->window);
    if (!c || c->win != e->window) {
        XWindowChanges wc = {.x = e->x, .y = e->y, .width = e->width, .height = e->height,
                             .border_width = e->border_width, .sibling = e->above, .stack_mode = e->detail};
        trap_errors();
        XConfigureWindow(dpy, e->window, e->value_mask, &wc);
        untrap_errors();
        return;
    }
    if (e->value_mask & CWBorderWidth) {
        const int d = e->border_width - c->old_border;  /* 境界線の幅を変えても、外側の左上は動かない */
        if (c->unmoved) c->dx -= d, c->dy -= d;
        if ((c->maximized || c->fullscreen) && c->sunmoved) c->sdx -= d, c->sdy -= d;
        c->old_border = e->border_width;
    }
    int x = c->x, y = c->y, w = c->w, h = c->h;
    if (!c->maximized && !c->fullscreen) {
        if (e->value_mask & CWWidth) w = e->width;
        if (e->value_mask & CWHeight) h = e->height;
        if (w != c->w || h != c->h) client_constrain(c, 0, &w, &h);
        keep_gravity(c, w, h, &x, &y);
        int gx = e->x, gy = e->y;
        apply_gravity(c, c->old_border, &gx, &gy);
        if (e->value_mask & CWX) x = gx;
        if (e->value_mask & CWY) y = gy;
    }
    if (x == c->x && y == c->y && w == c->w && h == c->h) client_send_configure(c);
    else if (e->value_mask & (CWX | CWY)) client_place(c, x, y, w, h);
    else place_resized(c, x, y, w, h);
    if (!app_places(c) && !c->maximized) client_keep_reachable(c);
    if (e->value_mask & CWStackMode && !(e->value_mask & CWSibling)) {
        if (e->detail == Above && (c == active || !client_shown(c))) {  /* フォーカスは、アプリが置いた場所のまま変えない。画面にないものは、出さない */
            to_front(c);
            restack();
            update_grabs();
        } else if (e->detail == Above) {
            client_raise(c);
        }
        if (e->detail == Below && !c->unmanaged_type) client_lower(c, false);
    }
}

void client_property(Client *c, Atom a)
{
    if (a == _NET_WM_STRUT || a == _NET_WM_STRUT_PARTIAL) {
        read_strut(c);
        panels_changed();
        return;
    }
    if (a == XA_WM_NAME || a == _NET_WM_NAME) {
        read_title(c);
        frame_draw(c);
        if (c->hidden) desktop_tray();
    } else if (a == WM_PROTOCOLS || a == XA_WM_HINTS) {
        bool input = c->input_hint, take = c->take_focus;
        Window group = c->group;
        if (a == WM_PROTOCOLS) read_protocols(c);
        else read_wm_hints(c);
        if (group != c->group) unite(c);
        if (active && (input != c->input_hint || take != c->take_focus || group != c->group)) {
            /* 受け取り方が変わったら、フォーカスを移し直す */
            reactivate((c == active || c == focused) && (input != c->input_hint || take != c->take_focus));
        }
    } else if (a == XA_WM_NORMAL_HINTS || a == XA_WM_TRANSIENT_FOR || a == _NET_WM_WINDOW_TYPE ||
               a == _MOTIF_WM_HINTS) {
        bool placed = app_places(c);
        if (a == XA_WM_NORMAL_HINTS) read_hints(c), c->rehinted = true;
        else read_type(c);
        FrameType t = choose_type(c);
        bool changed = t != c->type;
        Extents old = frame_extents(c);
        if (changed) {
            drag_client_gone(c);
            window_menu_gone(c);  /* 選べる項目が変わる */
            c->type = t;
            if (c->unmoved) {  /* 中身は枠の厚さの分だけずれるが、終わるときは元の位置に戻す */
                c->dx += frame_extents(c).l - old.l;
                c->dy += frame_extents(c).t - old.t;
            }
            if ((c->maximized || c->fullscreen) && c->sunmoved) {
                c->sdx += frame_extents(c).l - old.l;
                c->sdy += frame_extents(c).t - old.t;
            }
            set_extents(c);
        }
        if (c->maximized && c->fixed) {
            client_set_maximized(c, FILL_NONE);
        } else if (changed && c->maximized && c->filled && !c->fullscreen) {
            fill_screen(c, own_monitor(c));
        } else if (changed && c->maximized && !c->fullscreen) {  /* 枠の幅が変わっても、広げてある範囲は変えない */
            Extents e = frame_extents(c);
            int w = old.l + c->w + old.r - e.l - e.r, h = old.t + c->h + old.b - e.t - e.b;
            w = w > 1 ? w : 1;
            h = h > 1 ? h : 1;
            fit_limits(c, &w, &h);
            client_place(c, c->x, c->y, w, h);
        } else if (changed) {
            client_place(c, c->x, c->y, c->w, c->h);
        }
        /* 枠が細くなると、見えている部分が減る。パネルでなくなったときは、画面の外にいることがある */
        if ((changed || placed) && !app_places(c) && !c->maximized && !c->fullscreen) client_keep_reachable(c);
        ewmh_actions(c);
        if (a == XA_WM_NORMAL_HINTS && c->maximized && !c->fullscreen) {
            int w, h;
            fill_size(c, c->maximized, own_monitor(c), &w, &h);
            /* 最大の大きさが変わったので、広げられるところまで広げ直す。動かしてあれば、位置は変えない */
            if ((w != c->w || h != c->h) && c->filled) fill_screen(c, own_monitor(c));
            else if (w != c->w || h != c->h) client_place(c, c->x, c->y, w, h);
            client_keep_reachable(c);
        } else if (a == XA_WM_NORMAL_HINTS && !c->fullscreen) {
            /* 最小と最大だけを当てはめる。刻みや縦横比も当てはめると、端末が文字の大きさを変えるとき
               (ヒントを変えてから大きさを変える) に、途中の大きさが 1 回はさまる */
            int w = c->w, h = c->h;
            fit_limits(c, &w, &h);
            int x = c->x, y = c->y;
            keep_gravity(c, w, h, &x, &y);
            if (w != c->w || h != c->h) place_resized(c, x, y, w, h);
            if (!app_places(c)) client_keep_reachable(c);
        }
        if (a == XA_WM_TRANSIENT_FOR || a == _NET_WM_WINDOW_TYPE) {
            order_families();
            settle_type(c);
            unite(c);
            if (active && !active->unmanaged_type) reactivate(false);
            else activate_or_modal(front_usable(), false, false);
        }
    }
}
