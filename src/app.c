/* 付属アプリの共通部品。アプリはウィンドウマネージャとは別のプロセスで、ふつうのアプリとして動く */
#include "sxw.h"
#include <X11/Xatom.h>
#include <X11/extensions/shape.h>
#include <errno.h>
#include <poll.h>
#include <string.h>
#include <time.h>

int app_main(const char *name)
{
    static const struct { const char *name; int (*run)(void); } app[] = {
        {"about", about_main}, {"clock", clock_main},
    };
    for (size_t i = 0; i < sizeof app / sizeof *app; i++)
        if (!strcmp(name, app[i].name)) {
            draw_init();
            return app[i].run();
        }
    return -1;
}

/* w と h は論理ドット。大きさは変えられない */
Window app_window(const char *name, const char *title, int w, int h, AppFrame frame)
{
    Window win = XCreateSimpleWindow(dpy, root, 0, 0, w * scale, h * scale, 0, 0, pixel[L]);
    XSetWindowBackgroundPixmap(dpy, win, None);  /* 描き直すときにちらつかないように、背景を塗らせない */
    XStoreName(dpy, win, name);
    XChangeProperty(dpy, win, _NET_WM_NAME, UTF8_STRING, 8, PropModeReplace, (const unsigned char *)title, strlen(title));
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
    XSetWMProtocols(dpy, win, &WM_DELETE_WINDOW, 1);
    XDefineCursor(dpy, win, cursor_arrow);
    XSelectInput(dpy, win, ExposureMask | ButtonPressMask | ButtonReleaseMask | ButtonMotionMask | KeyPressMask);
    return win;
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
    return true;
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

/* 文字の付いたボタン */
void app_button(Canvas *v, const Rect *r, const char *label, bool down)
{
    int x1 = r->x + r->w - 1, y1 = r->y + r->h - 1;
    fill(v, r->x, r->y, x1, y1, down ? D : K);
    fill(v, r->x, r->y, x1 - 1, y1 - 1, down ? K : W);
    fill(v, r->x + 1, r->y + 1, x1 - 1, y1 - 1, D);
    int tw = text_width(label);
    text(v, r->x + (r->w - tw) / 2, r->y + (r->h - 11) / 2, tw, label, W);
}
