/* 付属アプリの共通部品。アプリはウィンドウマネージャとは別のプロセスで、ふつうのアプリとして動く */
#include "sxw.h"
#include <X11/Xatom.h>
#include <X11/extensions/shape.h>
#include <errno.h>
#include <locale.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int app_main(const char *name, const char *arg)
{
    static const struct { const char *name; int (*run)(void); int (*run_with)(const char *arg); } app[] = {
        {"about", about_main, NULL}, {"calc", calc_main, NULL}, {"chars", chars_main, NULL},
        {"clipboard", clipboard_main, NULL}, {"clock", clock_main, NULL}, {"console", NULL, console_main},
        {"drives", drives_main, NULL},
        {"edit", NULL, edit_main}, {"files", NULL, files_main}, {"iconmnt", NULL, iconmnt_main}, {"meminfo", meminfo_main, NULL}, {"panel", panel_main, NULL}, {"screenstate", screenstate_main, NULL},
        {"startscreen", startscreen_main, NULL}, {"trash", trash_main, NULL},
    };
    for (size_t i = 0; i < sizeof app / sizeof *app; i++)
        if (!strcmp(name, app[i].name)) {
            setlocale(LC_NUMERIC, "C");  /* 小数点をいつも . にする */
            draw_init();
            return app[i].run ? app[i].run() : app[i].run_with(arg);
        }
    return -1;
}

void app_title(Window w, const char *s)
{
    XChangeProperty(dpy, w, _NET_WM_NAME, UTF8_STRING, 8, PropModeReplace, (const unsigned char *)s, strlen(s));
}

/* w と h は論理ドット。大きさは変えられない */
Window app_window(const char *name, const char *title, int w, int h, AppFrame frame)
{
    Window win = XCreateSimpleWindow(dpy, root, 0, 0, w * scale, h * scale, 0, 0, pixel[L]);
    XSetWindowBackgroundPixmap(dpy, win, None);  /* 描き直すときにちらつかないように、背景を塗らせない */
    XSetWMProperties(dpy, win, NULL, NULL, NULL, 0, NULL, NULL, NULL);  /* WM_CLIENT_MACHINE を付ける */
    XStoreName(dpy, win, name);
    app_title(win, title);
    if (frame == APP_DIALOG)
        XChangeProperty(dpy, win, _NET_WM_WINDOW_TYPE, XA_ATOM, 32, PropModeReplace,
                        (unsigned char *)&_NET_WM_WINDOW_TYPE_DIALOG, 1);
    if (frame == APP_BARE) {
        long motif[5] = {2};  /* 装飾だけを指定し、何も付けない */
        XChangeProperty(dpy, win, _MOTIF_WM_HINTS, _MOTIF_WM_HINTS, 32, PropModeReplace, (unsigned char *)motif, 5);
    }
    XSizeHints h_ = {.flags = PMinSize | PMaxSize, .min_width = w * scale, .max_width = w * scale,
                     .min_height = h * scale, .max_height = h * scale};
    XSetWMNormalHints(dpy, win, &h_);
    XWMHints wm = {.flags = InputHint, .input = True};
    XSetWMHints(dpy, win, &wm);
    XClassHint ch = {(char *)name, "S-x-window"};
    XSetClassHint(dpy, win, &ch);
    long pid = getpid();
    XChangeProperty(dpy, win, XInternAtom(dpy, "_NET_WM_PID", False), XA_CARDINAL, 32, PropModeReplace,
                    (unsigned char *)&pid, 1);
    XSetWMProtocols(dpy, win, &WM_DELETE_WINDOW, 1);
    XDefineCursor(dpy, win, cursor_arrow);
    XSelectInput(dpy, win, ExposureMask | ButtonPressMask | ButtonReleaseMask | ButtonMotionMask | KeyPressMask |
                           PropertyChangeMask);
    return win;
}

/* 大きさを変えられるようにする。w と h は、いちばん小さい大きさ */
void app_resizable(Window win, int w, int h)
{
    XSizeHints z = {.flags = PMinSize | PResizeInc | PBaseSize, .min_width = w * scale, .min_height = h * scale,
                    .width_inc = scale, .height_inc = scale};
    XSetWMNormalHints(dpy, win, &z);
    XSelectInput(dpy, win, ExposureMask | ButtonPressMask | ButtonReleaseMask | ButtonMotionMask | KeyPressMask |
                           StructureNotifyMask | PropertyChangeMask);
}

/* 四角でないウィンドウの形。r は論理ドット */
void app_shape(Window w, const Rect *r, int n)
{
    XRectangle x[8];
    if (n > 8) n = 8;
    for (int i = 0; i < n; i++) x[i] = (XRectangle){r[i].x * scale, r[i].y * scale, r[i].w * scale, r[i].h * scale};
    XShapeCombineRectangles(dpy, w, ShapeBounding, 0, 0, x, n, ShapeSet, Unsorted);
}

/* イベントを 1 つ取る。ms ミリ秒 (負ならいつまでも) 待っても届かなければ false */
bool app_event(XEvent *e, int ms)
{
    XFlush(dpy);
    if (!XPending(dpy)) {
        struct pollfd p = {.fd = ConnectionNumber(dpy), .events = POLLIN};
        while (poll(&p, 1, ms) < 0 && errno == EINTR) {}
        if (!XPending(dpy)) return false;
    }
    XNextEvent(dpy, e);
    if (e->type == MappingNotify) XRefreshKeyboardMapping(&e->xmapping);
    return !XFilterEvent(e, None);  /* 日本語入力が使うイベントは渡さない */
}

bool app_closed(const XEvent *e)
{
    return e->type == ClientMessage && e->xclient.message_type == WM_PROTOCOLS && e->xclient.format == 32 &&
           (Atom)e->xclient.data.l[0] == WM_DELETE_WINDOW;
}

/* ウィンドウの移動をウィンドウマネージャに頼む。e は押したときのイベント */
void app_move(const XButtonEvent *e)
{
    XUngrabPointer(dpy, e->time);  /* 押したときの自動のグラブを放さないと、ウィンドウマネージャがグラブできない */
    XEvent m = {.xclient = {.type = ClientMessage, .window = e->window, .message_type = _NET_WM_MOVERESIZE, .format = 32}};
    m.xclient.data.l[0] = e->x_root;
    m.xclient.data.l[1] = e->y_root;
    m.xclient.data.l[2] = 8;  /* 移動 */
    m.xclient.data.l[3] = e->button;
    m.xclient.data.l[4] = 1;
    XSendEvent(dpy, root, False, SubstructureRedirectMask | SubstructureNotifyMask, &m);
}

bool app_in(const Rect *r, int px, int py)
{
    int x = px >= 0 ? px / scale : -1, y = py >= 0 ? py / scale : -1;
    return x >= r->x && y >= r->y && x < r->x + r->w && y < r->y + r->h;
}

/* 操作のイベントの時刻。選択範囲の持ち主になるときと、受け取るときに使う */
Time app_time(const XEvent *e)
{
    return e->type == KeyPress || e->type == KeyRelease ? e->xkey.time
           : e->type == ButtonPress || e->type == ButtonRelease ? e->xbutton.time : CurrentTime;
}

#define PASTE_MAX (64 << 20)

static char *copied;  /* クリップボードに置いている文字列 */
static Time copied_at;
static Window copied_by;

void app_copy(Window w, const char *s, Time t)
{
    char *p = strdup(s);
    if (!p) return;
    free(copied);
    copied = p;
    copied_at = t;
    copied_by = w;
    XSetSelectionOwner(dpy, XInternAtom(dpy, "CLIPBOARD", False), w, t);
}

/* from が閉じるので、クリップボードの持ち主を to に替える */
void app_hand_over(Window from, Window to)
{
    if (!copied || copied_by != from || XGetSelectionOwner(dpy, XInternAtom(dpy, "CLIPBOARD", False)) != from) return;
    copied_by = to;
    XSetSelectionOwner(dpy, XInternAtom(dpy, "CLIPBOARD", False), to, copied_at);
}

bool (*app_meanwhile)(void);

/* type のイベントを、until (now_ms の時刻) まで待つ */
static bool await(Window w, int type, XEvent *e, long long until)
{
    for (;;) {
        long long left = until - now_ms();
        if (left <= 0 || (app_meanwhile && !app_meanwhile())) return false;  /* 先に確かめないと、届き続ける間は終わらない */
        if (XCheckTypedWindowEvent(dpy, w, type, e)) return true;
        XFlush(dpy);
        struct pollfd p = {.fd = ConnectionNumber(dpy), .events = POLLIN};
        poll(&p, 1, left);
        XEventsQueued(dpy, QueuedAfterReading);
    }
}

/* prop に届いた分を f に足し、足した大きさを返す。受け取れなければ -1、分けて送られてくるなら -2、max を超えるなら -3 */
static long receive(Window w, Atom prop, size_t max, Fetched *f)
{
    int fmt;
    unsigned long n, rest;
    unsigned char *p = NULL;
    /* 分けて送る相手は、プロパティを消したのを見て次を送る */
    if (XGetWindowProperty(dpy, w, prop, 0, (max - f->len) / 4 + 1, True, AnyPropertyType, &f->type, &fmt, &n, &rest,
                           &p) != Success)
        return -1;
    long got = -1;
    if (rest) XDeleteProperty(dpy, w, prop);  /* 残りがあると、サーバーは消さない */
    size_t size = n * (fmt == 32 ? sizeof(long) : (size_t)fmt / 8);
    char *q;
    f->format = fmt;
    if (f->type == XInternAtom(dpy, "INCR", False)) got = -2;
    else if (rest || f->len + size > max) got = -3;
    else if (p && fmt && (q = realloc(f->data, f->len + size + 1))) {
        memcpy(q + f->len, p, size);
        q[f->len += size] = 0;
        f->data = q;
        got = size;
    }
    if (p) XFree(p);
    return got;
}

/* X サーバーの時刻。分からなければ CurrentTime */
static Time stamp(Window w)
{
    Atom a = XInternAtom(dpy, "_SXW_TIME", False);
    long long end = now_ms() + 1000;
    XEvent e;
    XChangeProperty(dpy, w, a, XA_INTEGER, 32, PropModeAppend, NULL, 0);
    while (await(w, PropertyNotify, &e, end))
        if (e.xproperty.atom == a) return e.xproperty.time;
    return CurrentTime;
}

static FetchStatus fetch(Window w, Atom target, size_t max, Time t, Fetched *f)
{
    Atom prop = XInternAtom(dpy, "_SXW_PASTE", False);
    XEvent e;
    XConvertSelection(dpy, XInternAtom(dpy, "CLIPBOARD", False), target, prop, w, t);
    const long long end = now_ms() + 1000, limit = end + 4000;  /* 少しずつ送り続けられても、合わせて 5 秒でやめる */
    do {
        if (!await(w, SelectionNotify, &e, end)) return FETCH_TIMEOUT;
    } while (e.xselection.selection != XInternAtom(dpy, "CLIPBOARD", False) || e.xselection.target != target || e.xselection.time != t ||
             (e.xselection.property != None && e.xselection.property != prop));
    if (e.xselection.property == None) return FETCH_REFUSED;
    while (XCheckTypedWindowEvent(dpy, w, PropertyNotify, &e)) {}
    long got = receive(w, prop, max, f);
    if (got >= 0) return FETCH_OK;
    if (got != -2) return got == -3 ? FETCH_BIG : FETCH_REFUSED;
    FetchStatus r = FETCH_TIMEOUT;
    bool drop = false;  /* 途中でやめると、送る側が待ち続ける。残りも受け取って捨てる */
    Atom type = None;
    int format = 0;
    while (await(w, PropertyNotify, &e, limit)) {
        if (e.xproperty.atom != prop || e.xproperty.state != PropertyNewValue) continue;
        long n = receive(w, prop, max, f);
        if (!n && !drop) {
            if (type) f->type = type, f->format = format;  /* 終わりを知らせる空のものは、種類が違ってもよい */
            return FETCH_OK;
        }
        if (n == -3 && !drop) {
            drop = true;
            r = FETCH_BIG;
        } else if (n <= 0 && n != -3) {
            if (!drop) r = FETCH_REFUSED;
            break;
        } else if (!drop && type && (f->type != type || f->format != format)) {  /* 途中で種類が変わった */
            drop = true;
            r = FETCH_REFUSED;
        }
        if (!type) type = f->type, format = f->format;
        if (drop) f->len = 0;
    }
    free(f->data);
    f->data = NULL;
    f->len = 0;
    return r;
}

/* クリップボードの中身を target の種類で受け取る。t が CurrentTime なら、いまの時刻で求める。1 秒待っても届かなければあきらめる。
   待っている間の操作は、受け取った後に処理される。data は使い終わったら free する */
FetchStatus app_fetch(Window w, Atom target, size_t max, Time t, Fetched *f)
{
    *f = (Fetched){0};
    if (t == CurrentTime) t = stamp(w);
    /* 毎回、別のウィンドウで受け取る。前に求めたものへの遅れた返事と混ざらず、途中でやめたときも、消えたことが
       送る側に伝わる */
    XSetWindowAttributes a = {.event_mask = PropertyChangeMask};
    Window in = XCreateWindow(dpy, w, -10, -10, 1, 1, 0, 0, InputOnly, CopyFromParent, CWEventMask, &a);
    FetchStatus r = fetch(in, target, max, t, f);
    XDestroyWindow(dpy, in);
    return r;
}

/* クリップボードの文字列を UTF-8 で受け取る。UTF8_STRING を渡せない持ち主には、STRING (ISO 8859-1) を求める */
FetchStatus app_fetch_text(Window w, size_t max, Time t, Fetched *f)
{
    FetchStatus r = app_fetch(w, UTF8_STRING, max, t, f);
    if (r != FETCH_REFUSED && (r != FETCH_OK || (f->type == UTF8_STRING && f->format == 8))) return r;
    free(f->data);
    r = app_fetch(w, XA_STRING, max, t, f);
    if (r != FETCH_OK) return r;
    char *s = f->type == XA_STRING && f->format == 8 ? malloc(f->len * 2 + 1) : NULL;
    size_t n = 0;
    for (size_t i = 0; s && i < f->len; i++) {
        unsigned char c = f->data[i];
        if (c >= 0x80) s[n++] = 0xc0 | c >> 6;
        s[n++] = c < 0x80 ? c : 0x80 | (c & 0x3f);
    }
    free(f->data);
    *f = (Fetched){.data = s, .len = n, .type = UTF8_STRING, .format = 8};
    if (!s) return FETCH_REFUSED;
    s[n] = 0;
    if (n <= max) return FETCH_OK;
    free(s);
    f->data = NULL;
    return FETCH_BIG;
}

/* クリップボードの文字列。使い終わったら free する。受け取れなければ NULL */
char *app_paste(Window w, Time t)
{
    Fetched f;
    /* 自分に求めると、答えられずに待つ。w がダイアログで、親のウィンドウが持っていることもある */
    if (copied && XGetSelectionOwner(dpy, XInternAtom(dpy, "CLIPBOARD", False)) == copied_by) return strdup(copied);
    if (app_fetch_text(w, PASTE_MAX, t, &f) == FETCH_OK &&
        !memchr(f.data, 0, f.len))  /* 途中に 0 があると、続きを見落とす */
        return f.data;
    free(f.data);
    return NULL;
}

/* 文字列を target の種類に直し、w の prop に入れる。できなければ false */
static bool convert(Window w, Atom target, Atom prop)
{
    Atom targets = XInternAtom(dpy, "TARGETS", False), stamp = XInternAtom(dpy, "TIMESTAMP", False);
    if (!copied || prop == None) return false;
    if (target == targets) {
        Atom list[] = {targets, stamp, XInternAtom(dpy, "MULTIPLE", False), UTF8_STRING};
        XChangeProperty(dpy, w, prop, XA_ATOM, 32, PropModeReplace, (unsigned char *)list, 4);
    } else if (target == stamp) {
        long at = copied_at;
        XChangeProperty(dpy, w, prop, XA_INTEGER, 32, PropModeReplace, (unsigned char *)&at, 1);
    } else if (target == UTF8_STRING)
        XChangeProperty(dpy, w, prop, UTF8_STRING, 8, PropModeReplace, (unsigned char *)copied, strlen(copied));
    else return false;
    return true;
}

/* 種類とプロパティの組が並んだプロパティを渡される。できなかったものは None にして返す。
   ICCCM では種類のほうを None にするが、Xt のようにプロパティを見るアプリもあるので、両方とも None にする */
static bool convert_many(Window w, Atom prop)
{
    unsigned long n = 0;
    Atom pair = XInternAtom(dpy, "ATOM_PAIR", False);
    long *p = prop != None ? get_prop(w, prop, pair, &n) : NULL;
    if (p && n >= 1024) {  /* get_prop はここまでしか読まない。一部だけ答えると、残りが失われる */
        XFree(p);
        p = NULL;
    }
    if (!p) return false;
    for (unsigned long i = 0; i + 1 < n; i += 2)
        if (!convert(w, p[i], p[i + 1])) p[i] = p[i + 1] = None;
    XChangeProperty(dpy, w, prop, pair, 32, PropModeReplace, (unsigned char *)p, n);
    XFree(p);
    return true;
}

/* クリップボードの持ち主としての仕事。そのイベントなら true */
bool app_clipboard(const XEvent *e)
{
    if (e->type == SelectionClear) {
        if (e->xselectionclear.window != copied_by) return true;  /* 自分の別のウィンドウに替えた */
        free(copied);
        copied = NULL;
        return true;
    }
    if (e->type != SelectionRequest) return false;
    const XSelectionRequestEvent *q = &e->xselectionrequest;
    bool many = q->target == XInternAtom(dpy, "MULTIPLE", False);
    Atom prop = q->property != None || many ? q->property : q->target;  /* 古い書き方のアプリは None を渡す */
    /* 持ち主になる前の時刻を指定した求めは、前の持ち主に宛てたもの */
    if (q->time != CurrentTime && copied_at != CurrentTime && (int32_t)((uint32_t)q->time - (uint32_t)copied_at) < 0) prop = None;
    trap_errors();  /* 求めた側のウィンドウは、もうないかもしれない */
    if (prop != None && !(many ? convert_many(q->requestor, prop) : convert(q->requestor, q->target, prop))) prop = None;
    XEvent r = {.xselection = {.type = SelectionNotify, .requestor = q->requestor, .selection = q->selection,
                               .target = q->target, .property = prop, .time = q->time}};
    XSendEvent(dpy, q->requestor, False, NoEventMask, &r);
    untrap_errors();
    return true;
}
