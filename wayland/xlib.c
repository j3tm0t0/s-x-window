/* src/ のウィンドウマネージャが使う Xlib の関数。X サーバーの代わりに、ウィンドウの木とプロパティとイベントの列を
   このプロセスの中に持ち、画面に出すものは wlroots の scene に置く。

   src/ が使う分だけを、使う範囲で実装してある。X の規則のうち、ここで守るもの:
   - 大きさの変わったウィンドウの中身は消え、Expose が届く
   - XUnmapWindow には UnmapNotify、XChangeProperty には PropertyNotify が届く (求めてあるとき)
   - なくなったウィンドウを指すと、BadWindow のエラーになる */
#include "wl.h"
#include <X11/Xatom.h>
#include <X11/Xresource.h>
#include <X11/extensions/XRes.h>
#include <X11/extensions/Xrandr.h>
#include <X11/extensions/shape.h>
#include <drm_fourcc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <wlr/interfaces/wlr_buffer.h>

#define ROOT 1
#define FIRST_ID 0x100

XState xs = {.focus = PointerRoot};

static struct wl_list windows;
static Window next_id = FIRST_ID;
static XErrorHandler on_error;

Time x_now(void)
{
    return (Time)(uint32_t)now_ms();
}

static void *must(void *p)
{
    if (p) return p;
    perror("s-x-window");
    exit(1);
}

/* ---- Display ---- */

/* DefaultScreen などのマクロが中を見るので、公開されている形のものを用意する */
static __typeof__(*(_XPrivDisplay)0) display;
static __typeof__(*((_XPrivDisplay)0)->screens) the_screen;
static Visual visual = {.class = TrueColor, .red_mask = 0xff0000, .green_mask = 0xff00, .blue_mask = 0xff, .bits_per_rgb = 8};

Display *XOpenDisplay(const char *name)
{
    (void)name;
    wl_list_init(&windows);
    if (!sv_start()) return NULL;
    XWin *r = must(calloc(1, sizeof *r));
    r->id = ROOT;
    r->mapped = true;
    r->tree = sv.stack;
    r->tree->node.data = r;
    wl_list_init(&r->pieces);
    wl_list_init(&r->props);
    wl_list_insert(&windows, &r->link);
    the_screen.root = ROOT;
    the_screen.root_visual = &visual;
    the_screen.root_depth = 24;
    the_screen.white_pixel = 0xffffff;
    display.screens = &the_screen;
    display.nscreens = 1;
    display.fd = sv_loop_fd();
    display.display_name = sv.xwayland ? (char *)sv.xwayland->display_name : "";
    x_set_root_size();
    return (Display *)&display;
}

int XCloseDisplay(Display *d)
{
    (void)d;
    sv_stop();
    return 0;
}

void x_set_root_size(void)
{
    Monitor *m;
    const int n = sv_monitors(&m);
    int w = 0, h = 0;
    for (int i = 0; i < n; i++) {
        if (m[i].r.x + m[i].r.w > w) w = m[i].r.x + m[i].r.w;
        if (m[i].r.y + m[i].r.h > h) h = m[i].r.y + m[i].r.h;
    }
    free(m);
    if (w < 1 || h < 1) return;  /* 画面が 1 つもない間は、前の大きさのままにする */
    the_screen.width = w;
    the_screen.height = h;
    XWin *r = x_find(ROOT);
    if (r) r->w = w, r->h = h;
}

/* ---- エラー ---- */

XErrorHandler XSetErrorHandler(XErrorHandler h)
{
    XErrorHandler old = on_error;
    on_error = h;
    return old;
}

static void fail(Window id)
{
    XErrorEvent e = {.type = 0, .resourceid = id, .error_code = BadWindow};
    if (on_error) on_error(dpy, &e);
}

int XGetErrorText(Display *d, int code, char *s, int n)
{
    (void)d;
    snprintf(s, n, "error %d", code);
    return 0;
}

int XSync(Display *d, Bool discard) { (void)d, (void)discard; return 0; }
int XGrabServer(Display *d) { (void)d; return 0; }
int XUngrabServer(Display *d) { (void)d; return 0; }
int XBell(Display *d, int percent) { (void)d, (void)percent; return 0; }
int XFree(void *p) { free(p); return 0; }
void XFreeStringList(char **l) { free(l); }

/* ---- イベントの列 ---- */

static XEvent *queue;
static int nqueue, room;
static Window reap;  /* 消えたことを知らせ終わったら捨てるウィンドウ */

void x_post(XEvent e)
{
    e.xany.display = dpy;
    if (nqueue == room) queue = must(realloc(queue, (room = room ? room * 2 : 64) * sizeof *queue));
    queue[nqueue++] = e;
}

bool x_events(void)
{
    return nqueue > 0;
}

static XEvent take(int i)
{
    const XEvent e = queue[i];
    memmove(queue + i, queue + i + 1, (--nqueue - i) * sizeof *queue);
    return e;
}

int XPending(Display *d)
{
    (void)d;
    if (nqueue) return nqueue;
    sv_flush();
    wl_event_loop_dispatch(sv.loop, 0);
    input_step();
    sv_flush();
    return nqueue;
}

int XEventsQueued(Display *d, int mode) { (void)d, (void)mode; return nqueue; }

static void destroy(XWin *w);

int XNextEvent(Display *d, XEvent *e)
{
    (void)d;
    if (reap) {
        XWin *w = x_find(reap);
        if (w && w->dead) destroy(w);
        reap = None;
    }
    while (!nqueue) {  /* 呼ぶ側は XPending で確かめているので、ふだんは待たない */
        XPending(d);
        if (!nqueue) usleep(1000);
    }
    *e = take(0);
    if (e->type == DestroyNotify) reap = e->xdestroywindow.window;
    return 0;
}

int XPeekEvent(Display *d, XEvent *e)
{
    (void)d;
    *e = queue[0];
    return 0;
}

Bool XCheckIfEvent(Display *d, XEvent *e, Bool (*want)(Display *, XEvent *, XPointer), XPointer arg)
{
    for (int i = 0; i < nqueue; i++) {
        XEvent v = queue[i];
        if (!want(d, &v, arg)) continue;
        *e = take(i);
        return True;
    }
    return False;
}

int XIfEvent(Display *d, XEvent *e, Bool (*want)(Display *, XEvent *, XPointer), XPointer arg)
{
    if (!XCheckIfEvent(d, e, want, arg)) memset(e, 0, sizeof *e), e->xproperty.time = x_now();
    return 0;
}

static Bool is_type(Display *d, XEvent *e, XPointer type)
{
    (void)d;
    return e->type == *(int *)type;
}

Bool XCheckTypedEvent(Display *d, int type, XEvent *e)
{
    return XCheckIfEvent(d, e, is_type, (XPointer)&type);
}

Bool XCheckTypedWindowEvent(Display *d, Window w, int type, XEvent *e)
{
    (void)d;
    for (int i = 0; i < nqueue; i++)
        if (queue[i].type == type && queue[i].xany.window == w) return *e = take(i), True;
    return False;
}

/* ---- アトム ---- */

static char **atoms;
static int natoms;
#define FIRST_ATOM 100  /* Xatom.h で番号の決まっているものより後 */

Atom XInternAtom(Display *d, const char *name, Bool only)
{
    (void)d;
    for (int i = 0; i < natoms; i++)
        if (!strcmp(atoms[i], name)) return FIRST_ATOM + i;
    if (only) return None;
    atoms = must(realloc(atoms, (natoms + 1) * sizeof *atoms));
    atoms[natoms] = must(strdup(name));
    return FIRST_ATOM + natoms++;
}

/* ---- プロパティ ---- */

typedef struct {
    struct wl_list link;
    Atom name, type;
    int format;
    unsigned long n;
    unsigned char *data;  /* 32 ビットのものは long の並び */
} Prop;

static size_t unit(int format)
{
    return format == 32 ? sizeof(long) : (size_t)format / 8;
}

static Prop *prop_of(XWin *w, Atom a)
{
    Prop *p;
    wl_list_for_each(p, &w->props, link) if (p->name == a) return p;
    return NULL;
}

void x_prop_changed(Window id, Atom a)
{
    XWin *w = x_find(id);
    if (!w || w->dead || !(w->mask & PropertyChangeMask)) return;
    x_post((XEvent){.xproperty = {.type = PropertyNotify, .window = id, .atom = a, .time = x_now(), .state = PropertyNewValue}});
}

/* ウィンドウマネージャが書いた _NET_WM_STATE を、アプリに伝える */
static void tell_state(XWin *w, const long *v, int n)
{
    bool vert = false, horz = false, full = false, on = false, hidden = false;
    for (int i = 0; i < n; i++) {
        const Atom a = v[i];
        if (a == _NET_WM_STATE_MAXIMIZED_VERT) vert = true;
        if (a == _NET_WM_STATE_MAXIMIZED_HORZ) horz = true;
        if (a == _NET_WM_STATE_FULLSCREEN) full = true;
        if (a == _NET_WM_STATE_FOCUSED) on = true;
        if (a == _NET_WM_STATE_HIDDEN) hidden = true;
    }
    sv_state(w->view, vert && horz, vert && !horz, full, on, hidden);
}

int XChangeProperty(Display *d, Window id, Atom a, Atom type, int format, int mode, const unsigned char *data, int n)
{
    (void)d, (void)mode;
    XWin *w = x_find(id);
    if (!w || w->dead) return fail(id), 0;
    Prop *p = prop_of(w, a);
    if (!p) {
        p = must(calloc(1, sizeof *p));
        p->name = a;
        wl_list_insert(&w->props, &p->link);
    }
    const size_t len = n * unit(format);
    unsigned char *copy = must(calloc(1, len + sizeof(long)));
    memcpy(copy, data, len);
    free(p->data);
    p->data = copy;
    p->type = type;
    p->format = format;
    p->n = n;
    if (a == _NET_WM_STATE && w->view && format == 32 && w->parent && w->parent->id != ROOT) tell_state(w, (const long *)copy, n);
    x_prop_changed(id, a);
    return 1;
}

int XDeleteProperty(Display *d, Window id, Atom a)
{
    (void)d;
    XWin *w = x_find(id);
    if (!w || w->dead) return fail(id), 0;
    Prop *p = prop_of(w, a);
    if (!p) return 1;
    wl_list_remove(&p->link);
    free(p->data);
    free(p);
    x_prop_changed(id, a);
    return 1;
}

int XGetWindowProperty(Display *d, Window id, Atom a, long at, long len, Bool del, Atom want, Atom *type, int *format,
                       unsigned long *n, unsigned long *left, unsigned char **data)
{
    (void)d, (void)at, (void)len, (void)del;  /* いつも先頭から読み、上限より長いものは置かない */
    *type = None;
    *format = 0;
    *n = *left = 0;
    *data = NULL;
    XWin *w = x_find(id);
    if (!w || w->dead) return fail(id), BadWindow;
    const Prop *p = prop_of(w, a);
    if (!p) return Success;
    *type = p->type;
    *format = p->format;
    if (want != AnyPropertyType && want != p->type) return Success;
    const size_t size = p->n * unit(p->format);
    *data = must(calloc(1, size + sizeof(long)));
    memcpy(*data, p->data, size);
    *n = p->n;
    return Success;
}

int Xutf8TextPropertyToTextList(Display *d, const XTextProperty *t, char ***list, int *n)
{
    (void)d, (void)t;
    *list = NULL;
    *n = 0;
    return -1;  /* 題名は、いつも _NET_WM_NAME にある */
}

/* ---- アプリのウィンドウの属性 ---- */

Status XGetWMNormalHints(Display *d, Window id, XSizeHints *h, long *given)
{
    (void)d;
    const XWin *w = x_find(id);
    *given = 0;
    if (!w || w->dead) return fail(id), 0;
    *h = w->hints;
    return 1;
}

Status XGetWMProtocols(Display *d, Window id, Atom **p, int *n)
{
    (void)d;
    const XWin *w = x_find(id);
    *n = 0;
    if (!w || w->dead || !w->view) return 0;
    *p = must(malloc(sizeof **p));
    **p = WM_DELETE_WINDOW;  /* 対応していない X のアプリは、wlroots が接続を切る */
    *n = 1;
    return 1;
}

XWMHints *XGetWMHints(Display *d, Window id)
{
    (void)d;
    const XWin *w = x_find(id);
    if (!w || w->dead) return fail(id), NULL;
    XWMHints *h = must(calloc(1, sizeof *h));
    h->flags = InputHint;
    h->input = w->input;
    return h;
}

Status XGetTransientForHint(Display *d, Window id, Window *t)
{
    (void)d;
    const XWin *w = x_find(id);
    *t = None;
    if (!w || w->dead) return fail(id), 0;
    *t = w->transient;
    return *t != None;
}

Status XGetClassHint(Display *d, Window id, XClassHint *h)
{
    (void)d;
    const XWin *w = x_find(id);
    h->res_name = h->res_class = NULL;
    if (!w || w->dead) return fail(id), 0;
    if (!w->class) return 0;
    h->res_name = must(strdup(w->name ? w->name : w->class));
    h->res_class = must(strdup(w->class));
    return 1;
}

Status XGetWMClientMachine(Display *d, Window id, XTextProperty *t) { (void)d, (void)id, (void)t; return 0; }

Status XResQueryVersion(Display *d, int *major, int *minor) { (void)d; return *major = 1, *minor = 2, 1; }

Status XResQueryClientIds(Display *d, long n, XResClientIdSpec *spec, long *got, XResClientIdValue **v)
{
    (void)d, (void)n;
    const XWin *w = x_find(spec->client);
    *got = 0;
    *v = NULL;
    if (!w || w->dead) return BadWindow;
    *v = must(calloc(1, sizeof **v + sizeof(int)));
    (*v)->spec = *spec;
    (*v)->length = sizeof(int);
    (*v)->value = *v + 1;
    *(int *)(*v)->value = w->view ? (int)w->pid : (int)getpid();
    *got = 1;
    return Success;
}

XResClientIdType XResGetClientIdType(XResClientIdValue *v) { (void)v; return XRES_CLIENT_ID_PID; }
pid_t XResGetClientPid(XResClientIdValue *v) { return *(int *)v->value; }
void XResClientIdsDestroy(long n, XResClientIdValue *v) { (void)n; free(v); }

int same_client(Display *d, XID a, XID b)
{
    (void)d;
    const XWin *p = x_find(a), *q = x_find(b);
    return p && q && p->owner == q->owner;
}

/* ---- 描いた絵 ---- */

struct Piece {
    struct wl_list link;
    int x, y, w, h;
    struct wlr_scene_rect *rect;      /* 塗りつぶし */
    struct wlr_scene_buffer *image;   /* 画像 */
    uint32_t color;
    Pixels *px;
};

static void pixels_destroy(struct wlr_buffer *b)
{
    Pixels *p = wl_container_of(b, p, base);
    wlr_buffer_finish(b);
    free(p->data);
    free(p);
}

static bool pixels_begin(struct wlr_buffer *b, uint32_t flags, void **data, uint32_t *format, size_t *stride)
{
    Pixels *p = wl_container_of(b, p, base);
    if (flags & WLR_BUFFER_DATA_PTR_ACCESS_WRITE) return false;
    *data = p->data;
    *format = p->format;
    *stride = b->width * 4;
    return true;
}

static void pixels_end(struct wlr_buffer *b) { (void)b; }

static const struct wlr_buffer_impl pixels_impl = {
    .destroy = pixels_destroy, .begin_data_ptr_access = pixels_begin, .end_data_ptr_access = pixels_end,
};

Pixels *pixels_new(int w, int h, bool alpha)
{
    Pixels *p = must(calloc(1, sizeof *p));
    p->data = must(calloc((size_t)w * h, 4));
    p->format = alpha ? DRM_FORMAT_ARGB8888 : DRM_FORMAT_XRGB8888;
    wlr_buffer_init(&p->base, &pixels_impl, w, h);
    return p;
}

static void drop_piece(Piece *p)
{
    wl_list_remove(&p->link);
    if (p->rect) wlr_scene_node_destroy(&p->rect->node);
    if (p->image) wlr_scene_node_destroy(&p->image->node);
    if (p->px) wlr_buffer_drop(&p->px->base);
    free(p);
}

static void clear_pieces(XWin *w)
{
    Piece *p, *t;
    wl_list_for_each_safe(p, t, &w->pieces, link) drop_piece(p);
}

static bool refuses(struct wlr_scene_buffer *b, double *x, double *y)
{
    (void)b, (void)x, (void)y;
    return false;
}

/* 枠の中の、アプリの絵の下に敷いた地の色。アプリの絵が小さいときだけ見せる。枠を自分で描くアプリの、丸めた角や影の
   後ろに出さないため */
static void show_backing(XWin *frame)
{
    XWin *w;
    wl_list_for_each(w, &windows, link) {
        if (w->parent != frame || !w->view) continue;
        Piece *p;
        wl_list_for_each(p, &frame->pieces, link)
            if (p->rect && p->x == w->x && p->y == w->y && p->w == w->w && p->h == w->h)
                wlr_scene_node_set_enabled(&p->rect->node, !w->covered && (!w->view->bare || w->view->full));
    }
}

void x_covered(XWin *w, bool on)
{
    w->covered = on;
    if (w->parent) show_backing(w->parent);
}

/* px か color の一方を描く。前に描いたもののうち、隠れるものは捨てる。px は引き取る */
static void paint(XWin *w, int x, int y, int pw, int ph, Pixels *px, uint32_t color)
{
    Piece *p, *t, *same = NULL;
    wl_list_for_each_safe(p, t, &w->pieces, link) {
        if (p->x == x && p->y == y && p->w == pw && p->h == ph && !p->px == !px) {
            same = p;
            continue;
        }
        if (p->x >= x && p->y >= y && p->x + p->w <= x + pw && p->y + p->h <= y + ph) drop_piece(p);
    }
    if (same && px) {
        if (same->px->format == px->format && !memcmp(same->px->data, px->data, (size_t)pw * ph * 4)) {
            wlr_buffer_drop(&px->base);
            return;
        }
        wlr_scene_buffer_set_buffer(same->image, &px->base);
        wlr_buffer_drop(&same->px->base);
        same->px = px;
        return;
    }
    const float c[4] = {(color >> 16 & 255) / 255.f, (color >> 8 & 255) / 255.f, (color & 255) / 255.f, 1};
    if (same) {
        if (same->color != color) wlr_scene_rect_set_color(same->rect, c);
        same->color = color;
        return;
    }
    p = must(calloc(1, sizeof *p));
    *p = (Piece){.x = x, .y = y, .w = pw, .h = ph, .color = color, .px = px};
    if (px) {
        p->image = must(wlr_scene_buffer_create(w->paint, &px->base));
        wlr_scene_buffer_set_filter_mode(p->image, WLR_SCALE_FILTER_NEAREST);  /* ドットの角を残す */
        if (w->no_input) p->image->point_accepts_input = refuses;
        wlr_scene_node_set_position(&p->image->node, x, y);
    } else {
        p->rect = must(wlr_scene_rect_create(w->paint, pw, ph, c));
        wlr_scene_node_set_position(&p->rect->node, x, y);
    }
    wl_list_insert(&w->pieces, &p->link);
    if (p->rect) show_backing(w);
}

/* 形の外を透明にする */
static bool in_shape(const XWin *w, int x, int y)
{
    for (int i = 0; i < w->nshape; i++) {
        const XRectangle *r = &w->shape[i];
        if (x >= r->x && y >= r->y && x < r->x + r->width && y < r->y + r->height) return true;
    }
    return !w->shape;
}

/* 単色のウィンドウ (ドラッグの間の破線) を、形のとおりに描く。短い線を 1 つずつ置くと数百個になって遅いので、同じ行か列に
   並ぶものを 1 枚の画像にまとめる */
static void paint_shape(XWin *w)
{
    clear_pieces(w);
    if (!w->has_bg) return;
    if (!w->shape) {
        paint(w, 0, 0, w->w, w->h, NULL, w->bg);
        return;
    }
    for (int i = 0, n; i < w->nshape; i = n) {
        const XRectangle a = w->shape[i];
        n = i + 1;
        const bool row = n < w->nshape && w->shape[n].y == a.y && w->shape[n].height == a.height;
        const bool col = !row && n < w->nshape && w->shape[n].x == a.x && w->shape[n].width == a.width;
        while (n < w->nshape && ((row && w->shape[n].y == a.y && w->shape[n].height == a.height) ||
                                 (col && w->shape[n].x == a.x && w->shape[n].width == a.width && w->shape[n].y > a.y)))
            n++;
        const XRectangle b = w->shape[n - 1];
        const int pw = b.x + b.width - a.x, ph = b.y + b.height - a.y;
        if (pw < 1 || ph < 1) continue;
        Pixels *px = pixels_new(pw, ph, true);
        for (int k = i; k < n; k++)
            for (int y = 0; y < w->shape[k].height; y++)
                for (int x = 0; x < w->shape[k].width; x++)
                    px->data[(size_t)(w->shape[k].y - a.y + y) * pw + w->shape[k].x - a.x + x] = 0xff000000 | w->bg;
        paint(w, a.x, a.y, pw, ph, px, 0);
    }
}

/* ---- 画像と GC ---- */

typedef struct { unsigned long fg; } Gc;

GC XCreateGC(Display *d, Drawable w, unsigned long mask, XGCValues *v)
{
    (void)d, (void)w, (void)mask, (void)v;
    return must(calloc(1, sizeof(Gc)));
}

int XFreeGC(Display *d, GC g) { (void)d; free(g); return 0; }
int XSetForeground(Display *d, GC g, unsigned long c) { (void)d; ((Gc *)g)->fg = c; return 0; }

static int image_put(XImage *im, int x, int y, unsigned long c)
{
    ((uint32_t *)(im->data + (size_t)im->bytes_per_line * y))[x] = c;
    return 1;
}

static int image_destroy(XImage *im)
{
    free(im->data);
    free(im);
    return 1;
}

XImage *XCreateImage(Display *d, Visual *v, unsigned int depth, int format, int offset, char *data, unsigned int w,
                     unsigned int h, int pad, int line)
{
    (void)d, (void)v, (void)offset, (void)pad, (void)line;
    XImage *im = calloc(1, sizeof *im);
    if (!im) return NULL;
    im->width = w;
    im->height = h;
    im->depth = depth;
    im->format = format;
    im->data = data;
    im->bits_per_pixel = 32;
    im->bytes_per_line = w * 4;
    im->f.put_pixel = image_put;
    im->f.destroy_image = image_destroy;
    return im;
}

int XPutImage(Display *d, Drawable id, GC g, XImage *im, int sx, int sy, int x, int y, unsigned int iw, unsigned int ih)
{
    (void)d, (void)g, (void)sx, (void)sy;  /* いつも全体を送る */
    XWin *w = x_find(id);
    if (!w) return fail(id), 0;
    const uint32_t *from = (const uint32_t *)im->data;
    if (w->pix) {
        for (int j = 0; j < (int)ih; j++)
            for (int i = 0; i < (int)iw; i++)
                if (x + i >= 0 && y + j >= 0 && x + i < w->w && y + j < w->h) w->pix[(y + j) * w->w + x + i] = from[j * iw + i];
        return 0;
    }
    if (w->input_only || iw < 1 || ih < 1) return 0;
    /* はみ出す分は切る。小さくしたウィンドウの外に描くことがある */
    int cw = x + (int)iw > w->w ? w->w - x : (int)iw, ch = y + (int)ih > w->h ? w->h - y : (int)ih;
    if (x < 0 || y < 0 || cw < 1 || ch < 1) return 0;
    Pixels *px = pixels_new(cw, ch, w->shape);
    for (int j = 0; j < ch; j++)
        for (int i = 0; i < cw; i++)
            px->data[j * cw + i] = in_shape(w, x + i, y + j) ? 0xff000000 | from[j * iw + i] : 0;
    paint(w, x, y, cw, ch, px, 0);
    return 0;
}

int XFillRectangle(Display *d, Drawable id, GC g, int x, int y, unsigned int rw, unsigned int rh)
{
    (void)d;
    XWin *w = x_find(id);
    if (!w) return fail(id), 0;
    const uint32_t c = ((Gc *)g)->fg;
    int x1 = x + (int)rw > w->w ? w->w : x + (int)rw, y1 = y + (int)rh > w->h ? w->h : y + (int)rh;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x1 <= x || y1 <= y) return 0;
    if (!w->pix) {
        if (!w->input_only) paint(w, x, y, x1 - x, y1 - y, NULL, c);
        return 0;
    }
    for (int j = y; j < y1; j++)
        for (int i = x; i < x1; i++) w->pix[j * w->w + i] = c;
    return 0;
}

Status XAllocColor(Display *d, Colormap m, XColor *c)
{
    (void)d, (void)m;
    c->pixel = (unsigned long)(c->red >> 8) << 16 | (c->green >> 8) << 8 | c->blue >> 8;
    return 1;
}

/* ---- ウィンドウの木 ---- */

XWin *x_find(Window id)
{
    XWin *w;
    if (!id) return NULL;
    wl_list_for_each(w, &windows, link) if (w->id == id) return w;
    return NULL;
}

void x_origin(const XWin *w, int *x, int *y)
{
    *x = *y = 0;
    for (; w; w = w->parent) *x += w->x, *y += w->y;
}

static bool viewable(const XWin *w)
{
    for (; w; w = w->parent)
        if (!w->mapped) return false;
    return true;
}

static XWin *create(XWin *parent, int x, int y, int w, int h)
{
    XWin *n = must(calloc(1, sizeof *n));
    n->id = next_id++;
    n->parent = parent;
    n->x = x, n->y = y, n->w = w, n->h = h;
    wl_list_init(&n->pieces);
    wl_list_init(&n->props);
    wl_list_insert(&windows, &n->link);
    return n;
}

static void add_tree(XWin *w, struct wlr_scene_tree *in)
{
    w->tree = must(wlr_scene_tree_create(in));
    w->tree->node.data = w;
    w->paint = must(wlr_scene_tree_create(w->tree));
    wlr_scene_node_set_enabled(&w->tree->node, w->mapped);
    wlr_scene_node_set_position(&w->tree->node, w->x, w->y);
}

static void destroy(XWin *w)
{
    for (bool again = true; again;) {  /* 中のウィンドウも消える */
        again = false;
        XWin *c;
        wl_list_for_each(c, &windows, link)
            if (c->parent == w) {
                destroy(c);
                again = true;
                break;
            }
    }
    if (w->view) {  /* 枠より後に残ることはないはずだが、残っていればアプリの絵を守る */
        wlr_scene_node_reparent(&w->view->tree->node, sv.limbo);
        w->view->id = None;
    }
    clear_pieces(w);
    if (w->tree) wlr_scene_node_destroy(&w->tree->node);
    Prop *p, *t;
    wl_list_for_each_safe(p, t, &w->props, link) {
        free(p->data);
        free(p);
    }
    if (xs.focus == w->id) xs.focus = PointerRoot, sv.focus_dirty = true;
    wl_list_remove(&w->link);
    free(w->shape);
    free(w->pix);
    free(w->name);
    free(w->class);
    free(w);
    sv.dirty = sv.order_dirty = true;
}

static void expose(XWin *w)
{
    if (!(w->mask & ExposureMask) || !viewable(w)) return;
    x_post((XEvent){.xexpose = {.type = Expose, .window = w->id, .width = w->w, .height = w->h}});
}

Window XCreateWindow(Display *d, Window parent, int x, int y, unsigned int w, unsigned int h, unsigned int border, int depth,
                     unsigned int class, Visual *v, unsigned long mask, XSetWindowAttributes *a)
{
    (void)d, (void)border, (void)depth, (void)v;
    XWin *p = x_find(parent);
    if (!p) return fail(parent), None;
    XWin *n = create(p, x, y, w, h);
    n->input_only = class == InputOnly;
    if (mask & CWOverrideRedirect) n->override = a->override_redirect;
    if (mask & CWEventMask) n->mask = a->event_mask;
    if (mask & CWBackPixel) n->has_bg = true, n->bg = a->background_pixel;
    if (n->input_only) return n->id;
    /* メニュー、音量の表示、ドラッグの破線は、アプリが開いたメニューよりも前に出す */
    const bool over = mask & CWSaveUnder || n->has_bg;
    add_tree(n, over ? sv.over : p->tree);
    return n->id;
}

Window XCreateSimpleWindow(Display *d, Window parent, int x, int y, unsigned int w, unsigned int h, unsigned int border,
                           unsigned long edge, unsigned long bg)
{
    (void)edge, (void)bg;
    return XCreateWindow(d, parent, x, y, w, h, border, 0, InputOnly, NULL, 0, NULL);  /* 見えないものにしか使わない */
}

int XDestroyWindow(Display *d, Window id)
{
    (void)d;
    XWin *w = x_find(id);
    if (!w || id == ROOT) return fail(id), 0;
    destroy(w);
    return 1;
}

int XMapWindow(Display *d, Window id)
{
    (void)d;
    XWin *w = x_find(id);
    if (!w || w->dead) return fail(id), 0;
    if (w->mapped) return 1;
    w->mapped = true;
    if (w->tree) wlr_scene_node_set_enabled(&w->tree->node, true);
    if (w->has_bg && wl_list_empty(&w->pieces)) paint_shape(w);
    sv.dirty = sv.order_dirty = true;
    expose(w);
    return 1;
}

int XRaiseWindow(Display *d, Window id)
{
    (void)d;
    XWin *w = x_find(id);
    if (!w || w->dead) return fail(id), 0;
    if (w->tree) wlr_scene_node_raise_to_top(&w->tree->node);
    sv.dirty = sv.order_dirty = true;
    return 1;
}

int XLowerWindow(Display *d, Window id)
{
    (void)d;
    XWin *w = x_find(id);
    if (!w || w->dead) return fail(id), 0;
    if (w->tree) wlr_scene_node_lower_to_bottom(&w->tree->node);
    sv.dirty = sv.order_dirty = true;
    return 1;
}

int XMapRaised(Display *d, Window id)
{
    XRaiseWindow(d, id);
    return XMapWindow(d, id);
}

static void tell_unmap(const XWin *w, bool sent)
{
    if (w->mask & StructureNotifyMask)
        x_post((XEvent){.xunmap = {.type = UnmapNotify, .event = w->id, .window = w->id, .send_event = sent}});
}

int XUnmapWindow(Display *d, Window id)
{
    (void)d;
    XWin *w = x_find(id);
    if (!w || w->dead) return fail(id), 0;
    if (!w->mapped) return 1;
    w->mapped = false;
    if (w->tree) wlr_scene_node_set_enabled(&w->tree->node, false);
    if (xs.focus == id) xs.focus = PointerRoot, sv.focus_dirty = true;
    tell_unmap(w, false);
    sv.dirty = sv.order_dirty = true;
    return 1;
}

int XMoveResizeWindow(Display *d, Window id, int x, int y, unsigned int nw, unsigned int nh)
{
    (void)d;
    XWin *w = x_find(id);
    if (!w || w->dead) return fail(id), 0;
    const bool resized = w->w != (int)nw || w->h != (int)nh;
    if (!resized && w->x == x && w->y == y) return 1;
    w->x = x, w->y = y, w->w = nw, w->h = nh;
    if (w->tree) wlr_scene_node_set_position(&w->tree->node, x, y);
    sv.dirty = true;
    if (!resized || !w->tree || w->view) return 1;
    if (w->has_bg) {
        if (!w->shape) paint_shape(w);  /* 形があれば、続けて形を変えたときに描く */
        return 1;
    }
    clear_pieces(w);
    expose(w);
    return 1;
}

int XMoveWindow(Display *d, Window id, int x, int y)
{
    const XWin *w = x_find(id);
    return w ? XMoveResizeWindow(d, id, x, y, w->w, w->h) : 0;
}

int XResizeWindow(Display *d, Window id, unsigned int nw, unsigned int nh)
{
    const XWin *w = x_find(id);
    return w ? XMoveResizeWindow(d, id, w->x, w->y, nw, nh) : 0;
}

/* a を b のすぐ前か後ろに置く */
static void place(XWin *a, XWin *b, bool above)
{
    if (!a || !b || !a->tree || !b->tree || a == b || a->tree->node.parent != b->tree->node.parent) return;
    if (above) wlr_scene_node_place_above(&a->tree->node, &b->tree->node);
    else wlr_scene_node_place_below(&a->tree->node, &b->tree->node);
    sv.dirty = sv.order_dirty = true;
}

int XConfigureWindow(Display *d, Window id, unsigned int mask, XWindowChanges *c)
{
    XWin *w = x_find(id);
    if (!w || w->dead) return fail(id), 0;
    if (mask & CWSibling && mask & CWStackMode) place(w, x_find(c->sibling), c->stack_mode == Above);
    if (mask & (CWX | CWY | CWWidth | CWHeight))
        XMoveResizeWindow(d, id, mask & CWX ? c->x : w->x, mask & CWY ? c->y : w->y, mask & CWWidth ? c->width : w->w,
                          mask & CWHeight ? c->height : w->h);
    return 1;
}

int XRestackWindows(Display *d, Window *w, int n)
{
    (void)d;
    for (int i = 1; i < n; i++) place(x_find(w[i]), x_find(w[i - 1]), false);
    return 1;
}

int XReparentWindow(Display *d, Window id, Window to, int x, int y)
{
    (void)d;
    XWin *w = x_find(id), *p = x_find(to);
    if (!w || !p || w->dead) return fail(id), 0;
    if (w->mapped) tell_unmap(w, false);
    w->parent = p;
    w->x = x, w->y = y;
    if (w->tree && p->tree) {
        wlr_scene_node_reparent(&w->tree->node, p->tree);
        wlr_scene_node_set_position(&w->tree->node, x, y);
    }
    sv.dirty = sv.order_dirty = true;
    return 1;
}

Status XQueryTree(Display *d, Window id, Window *r, Window *parent, Window **kids, unsigned int *n)
{
    (void)d;
    XWin *w = x_find(id);
    *r = ROOT;
    *parent = None;
    *kids = NULL;
    *n = 0;
    if (!w || w->dead) return fail(id), 0;
    if (w->parent) *parent = w->parent->id;
    if (!w->tree) return 1;
    *kids = must(malloc((wl_list_length(&w->tree->children) + 1) * sizeof **kids));
    struct wlr_scene_node *c;
    wl_list_for_each(c, &w->tree->children, link) {  /* 奥から順 */
        const XWin *k = c->data;
        if (k) (*kids)[(*n)++] = k->id;
    }
    return 1;
}

Status XGetWindowAttributes(Display *d, Window id, XWindowAttributes *a)
{
    (void)d;
    const XWin *w = x_find(id);
    memset(a, 0, sizeof *a);
    if (!w || w->dead) return fail(id), 0;
    a->x = w->x, a->y = w->y, a->width = w->w, a->height = w->h;
    a->class = w->input_only ? InputOnly : InputOutput;
    a->override_redirect = w->override;
    a->map_state = !w->mapped ? IsUnmapped : viewable(w) ? IsViewable : IsUnviewable;
    a->your_event_mask = w->mask;
    a->root = ROOT;
    return 1;
}

int XSelectInput(Display *d, Window id, long mask)
{
    (void)d;
    XWin *w = x_find(id);
    if (!w || w->dead) return fail(id), 0;
    w->mask = mask;
    return 1;
}

int XSetWindowBorderWidth(Display *d, Window w, unsigned int n) { (void)d, (void)w, (void)n; return 1; }
int XAddToSaveSet(Display *d, Window w) { (void)d, (void)w; return 1; }
int XRemoveFromSaveSet(Display *d, Window w) { (void)d, (void)w; return 1; }
int XClearWindow(Display *d, Window w) { (void)d, (void)w; return 1; }
int XDefineCursor(Display *d, Window w, Cursor c) { (void)d, (void)w, (void)c; return 1; }

/* ---- 形 ---- */

void XShapeCombineRectangles(Display *d, Window id, int kind, int dx, int dy, XRectangle *r, int n, int op, int order)
{
    (void)d, (void)dx, (void)dy, (void)op, (void)order;
    XWin *w = x_find(id);
    if (!w) return fail(id);
    if (kind == ShapeInput) {  /* 音量の表示だけが、空の形にして使う */
        w->no_input = !n;
        return;
    }
    free(w->shape);
    w->shape = must(malloc((n + 1) * sizeof *w->shape));
    memcpy(w->shape, r, n * sizeof *r);
    w->nshape = n;
    if (w->has_bg) paint_shape(w);
}

void XShapeCombineMask(Display *d, Window id, int kind, int x, int y, Pixmap m, int op)
{
    (void)d, (void)x, (void)y, (void)m, (void)op;
    XWin *w = x_find(id);
    if (!w || kind == ShapeInput) return;
    free(w->shape);
    w->shape = NULL;
    w->nshape = 0;
}

void XShapeCombineShape(Display *d, Window w, int kind, int x, int y, Window from, int fk, int op)
{
    (void)d, (void)w, (void)kind, (void)x, (void)y, (void)from, (void)fk, (void)op;  /* アプリの絵の透けた部分は、もともと後ろが見える */
}

void XShapeSelectInput(Display *d, Window w, unsigned long mask) { (void)d, (void)w, (void)mask; }
Bool XShapeQueryExtension(Display *d, int *ev, int *er) { (void)d, (void)ev, (void)er; return False; }

Status XShapeQueryExtents(Display *d, Window w, Bool *shaped, int *x, int *y, unsigned int *bw, unsigned int *bh, Bool *clip,
                          int *cx, int *cy, unsigned int *cw, unsigned int *ch)
{
    (void)d, (void)w, (void)x, (void)y, (void)bw, (void)bh, (void)clip, (void)cx, (void)cy, (void)cw, (void)ch;
    *shaped = False;
    return 1;
}

/* ---- Pixmap とカーソル ---- */

Pixmap XCreatePixmap(Display *d, Drawable on, unsigned int w, unsigned int h, unsigned int depth)
{
    (void)d, (void)on, (void)depth;
    XWin *p = create(NULL, 0, 0, w, h);
    p->pix = must(calloc((size_t)w * h, 4));
    return p->id;
}

int XFreePixmap(Display *d, Pixmap id)
{
    (void)d;
    XWin *p = x_find(id);
    if (p && p->pix) destroy(p);
    return 1;
}

int XSetWindowBackgroundPixmap(Display *d, Window id, Pixmap pm)
{
    (void)d;
    const XWin *p = x_find(pm);
    if (id == ROOT && p && p->pix) sv_wallpaper(p->pix, p->w, p->h);
    return 1;
}

Cursor XCreatePixmapCursor(Display *d, Pixmap src, Pixmap mask, XColor *fg, XColor *bg, unsigned int x, unsigned int y)
{
    (void)x, (void)y;  /* 矢印の先は、いつも左上 */
    const XWin *s = x_find(src), *m = x_find(mask);
    if (!s || !m) return None;
    XAllocColor(d, 0, fg);
    XAllocColor(d, 0, bg);
    Pixels *p = pixels_new(s->w, s->h, true);
    for (int i = 0; i < s->w * s->h; i++) p->data[i] = m->pix[i] ? 0xff000000 | (s->pix[i] ? fg->pixel : bg->pixel) : 0;
    sv_arrow(p);
    return 1;
}

/* ---- フォーカスとグラブ ---- */

int XSetInputFocus(Display *d, Window id, int revert, Time t)
{
    (void)d, (void)revert, (void)t;
    if (id != PointerRoot && id != None && !x_find(id)) return fail(id), 0;
    if (xs.focus != id) sv.focus_dirty = true;
    xs.focus = id;
    return 1;
}

int XGetInputFocus(Display *d, Window *w, int *revert)
{
    (void)d;
    *w = xs.focus;
    *revert = RevertToPointerRoot;
    return 1;
}

int XGrabPointer(Display *d, Window w, Bool owner, unsigned int mask, int pm, int km, Window confine, Cursor c, Time t)
{
    (void)d, (void)w, (void)owner, (void)mask, (void)pm, (void)km, (void)confine, (void)c, (void)t;
    if (sv.locked) return AlreadyGrabbed;
    xs.pointer = true;
    input_grab_changed();
    return GrabSuccess;
}

int XUngrabPointer(Display *d, Time t)
{
    (void)d, (void)t;
    xs.pointer = false;
    input_grab_changed();
    return 1;
}

int XGrabKeyboard(Display *d, Window w, Bool owner, int pm, int km, Time t)
{
    (void)d, (void)w, (void)owner, (void)pm, (void)km, (void)t;
    if (sv.locked) return AlreadyGrabbed;
    xs.keyboard = true;
    return GrabSuccess;
}

int XUngrabKeyboard(Display *d, Time t)
{
    (void)d, (void)t;
    xs.keyboard = false;
    return 1;
}

int XGrabButton(Display *d, unsigned int b, unsigned int mods, Window id, Bool owner, unsigned int mask, int pm, int km,
                Window confine, Cursor c)
{
    (void)d, (void)b, (void)mods, (void)owner, (void)mask, (void)pm, (void)km, (void)confine, (void)c;
    XWin *w = x_find(id);
    if (w) w->button_grab = true;
    return 1;
}

int XUngrabButton(Display *d, unsigned int b, unsigned int mods, Window id)
{
    (void)d, (void)b, (void)mods;
    XWin *w = x_find(id);
    if (w) w->button_grab = false;
    return 1;
}

int XAllowEvents(Display *d, int mode, Time t)
{
    (void)d, (void)t;
    input_allow(mode == ReplayPointer);
    return 1;
}

static struct { KeyCode k; unsigned int mods; } *grabs;
static int ngrabs;

int XGrabKey(Display *d, int k, unsigned int mods, Window w, Bool owner, int pm, int km)
{
    (void)d, (void)w, (void)owner, (void)pm, (void)km;
    grabs = must(realloc(grabs, (ngrabs + 1) * sizeof *grabs));
    grabs[ngrabs].k = k;
    grabs[ngrabs++].mods = mods;
    return 1;
}

int XUngrabKey(Display *d, int k, unsigned int mods, Window w)
{
    (void)d, (void)k, (void)mods, (void)w;  /* いつもすべてのキーを外す */
    ngrabs = 0;
    return 1;
}

bool x_key_grabbed(KeyCode k, unsigned int mods)
{
    for (int i = 0; i < ngrabs; i++)
        if (grabs[i].k == k && grabs[i].mods == mods) return true;
    return false;
}

Bool XQueryPointer(Display *d, Window w, Window *r, Window *child, int *x, int *y, int *wx, int *wy, unsigned int *mask)
{
    (void)d, (void)w;
    *r = ROOT;
    *child = None;
    input_query(x, y, mask);
    *wx = *x, *wy = *y;
    return True;
}

/* ---- キー ---- */

KeySym XStringToKeysym(const char *s) { return xkb_keysym_from_name(s, XKB_KEYSYM_NO_FLAGS); }

void XConvertCase(KeySym k, KeySym *lower, KeySym *upper)
{
    *lower = xkb_keysym_to_lower(k);
    *upper = xkb_keysym_to_upper(k);
}

static KeySym sym_at(KeyCode k, xkb_level_index_t level)
{
    const xkb_keysym_t *s;
    return xkb_keymap_key_get_syms_by_level(input_keymap(), k, 0, level, &s) == 1 ? s[0] : NoSymbol;
}

KeyCode XKeysymToKeycode(Display *d, KeySym sym)
{
    (void)d;
    for (xkb_level_index_t l = 0; l < 4; l++)
        for (int k = 8; k < 256; k++)
            if (l < xkb_keymap_num_levels_for_key(input_keymap(), k, 0) && sym_at(k, l) == sym) return k;
    return 0;
}

KeySym XLookupKeysym(XKeyEvent *e, int i) { return sym_at(e->keycode, i); }

XModifierKeymap *XGetModifierMapping(Display *d)
{
    (void)d;
    XModifierKeymap *m = must(calloc(1, sizeof *m));
    m->max_keypermod = 1;
    m->modifiermap = must(calloc(8, 1));
    m->modifiermap[4] = XKeysymToKeycode(d, XKB_KEY_Num_Lock);  /* xkeyboard-config では、いつも Mod2 */
    return m;
}

int XFreeModifiermap(XModifierKeymap *m)
{
    free(m->modifiermap);
    free(m);
    return 1;
}

int XRefreshKeyboardMapping(XMappingEvent *e) { (void)e; return 1; }

/* ---- 選択の持ち主とメッセージ ---- */

static struct { Atom sel; Window w; } *owners;
static int nowners;

Window XGetSelectionOwner(Display *d, Atom sel)
{
    (void)d;
    for (int i = 0; i < nowners; i++)
        if (owners[i].sel == sel) return x_find(owners[i].w) ? owners[i].w : None;
    return None;
}

int XSetSelectionOwner(Display *d, Atom sel, Window w, Time t)
{
    (void)d, (void)t;
    for (int i = 0; i < nowners; i++)
        if (owners[i].sel == sel) return owners[i].w = w, 1;
    owners = must(realloc(owners, (nowners + 1) * sizeof *owners));
    owners[nowners].sel = sel;
    owners[nowners++].w = w;
    return 1;
}

Status XSendEvent(Display *d, Window id, Bool propagate, long mask, XEvent *e)
{
    (void)d, (void)propagate, (void)mask;
    XWin *w = x_find(id);
    if (!w || w->dead) return fail(id), 0;
    if (!w->view) return 1;
    if (e->type == ConfigureNotify) w->view->force = sv.dirty = true;
    if (e->type == ClientMessage && e->xclient.message_type == WM_PROTOCOLS && (Atom)e->xclient.data.l[0] == WM_DELETE_WINDOW)
        sv_close(w->view);
    return 1;
}

int XKillClient(Display *d, XID id)
{
    (void)d;
    XWin *w = x_find(id);
    if (w && w->view) sv_close(w->view);
    return 1;
}

/* ---- 画面 ---- */

XRRMonitorInfo *XRRGetMonitors(Display *d, Window w, Bool active, int *n)
{
    (void)w, (void)active;
    Monitor *m;
    *n = sv_monitors(&m);
    XRRMonitorInfo *r = must(calloc(*n + 1, sizeof *r));
    for (int i = 0; i < *n; i++) {
        r[i].name = XInternAtom(d, m[i].name, False);
        r[i].primary = !i;
        r[i].x = m[i].r.x, r[i].y = m[i].r.y, r[i].width = m[i].r.w, r[i].height = m[i].r.h;
        r[i].mwidth = m[i].mm_w, r[i].mheight = m[i].mm_h;
    }
    free(m);
    return r;
}

void XRRFreeMonitors(XRRMonitorInfo *m) { free(m); }
Bool XRRQueryExtension(Display *d, int *ev, int *er) { (void)d, (void)ev, (void)er; return False; }
void XRRSelectInput(Display *d, Window w, int mask) { (void)d, (void)w, (void)mask; }
int XRRUpdateConfiguration(XEvent *e) { (void)e; return 1; }

/* ---- server.c から ---- */

void x_open(View *v, int x, int y, int w, int h)
{
    XWin *n = create(x_find(ROOT), x, y, w, h);
    n->view = v;
    n->input = true;
    add_tree(n, sv.stack);
    wlr_scene_node_reparent(&v->tree->node, n->tree);
    wlr_scene_node_set_position(&v->tree->node, 0, 0);
    v->id = n->id;
}

void x_request_map(View *v)
{
    x_post((XEvent){.xmaprequest = {.type = MapRequest, .parent = ROOT, .window = v->id}});
}

/* アプリがウィンドウを閉じた。ウィンドウマネージャに知らせ終わるまで、番号だけを残す */
void x_gone(View *v)
{
    XWin *w = x_find(v->id);
    v->id = None;
    if (!w) return;
    wlr_scene_node_reparent(&v->tree->node, sv.limbo);
    w->view = NULL;
    w->dead = true;
    w->mapped = false;
    wlr_scene_node_set_enabled(&w->tree->node, false);
    if (xs.focus == w->id) xs.focus = PointerRoot, sv.focus_dirty = true;
    x_post((XEvent){.xdestroywindow = {.type = DestroyNotify, .event = w->id, .window = w->id}});
}

void x_message(Window id, Atom type, long a, long b, long c, long d)
{
    XEvent e = {.xclient = {.type = ClientMessage, .window = id, .message_type = type, .format = 32}};
    e.xclient.data.l[0] = a;
    e.xclient.data.l[1] = b;
    e.xclient.data.l[2] = c;
    e.xclient.data.l[3] = d;
    x_post(e);
}

void x_screens_changed(void)
{
    x_set_root_size();
    x_post((XEvent){.xconfigure = {.type = ConfigureNotify, .event = ROOT, .window = ROOT, .width = the_screen.width,
                                   .height = the_screen.height}});
}

/* ---- 使わないもの ---- */

/* X のアプリに倍率を伝える仕組み (src/xsettings.c)。画面ごとの拡大はコンポジタがする */
void xsettings_init(void) {}
bool xsettings_lost(Window w) { (void)w; return false; }
void xsettings_tini(void) {}
