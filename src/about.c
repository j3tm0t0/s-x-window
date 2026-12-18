/* 「シェル情報」のダイアログ。ウィンドウマネージャとは別のプロセスで、ふつうのアプリとして動く */
#include "sxw.h"
#include <X11/Xatom.h>
#include <X11/keysym.h>
#include <stdio.h>
#include <string.h>
#include <sys/utsname.h>

#define AW 226
#define AH 130
#define BX 184
#define BY 108
#define BW 32
#define BH 16

static void draw(Window w, bool down)
{
    Canvas v = canvas_new(AW, AH, L);
    struct utsname un = {0};
    char s[160];
    uname(&un);
    text(&v, 16, 14, AW - 20, "s-x-window  ver " VERSION, K);
    text(&v, 16, 34, AW - 20, "えせえっくす うぃんどう", K);
    snprintf(s, sizeof s, "%s %.40s", un.sysname, un.release);
    text(&v, 16, 60, AW - 20, s, K);
    snprintf(s, sizeof s, "%.40s %d", ServerVendor(dpy), VendorRelease(dpy));
    text(&v, 16, 76, AW - 20, s, K);
    fill(&v, BX, BY, BX + BW, BY + BH, down ? D : K);
    fill(&v, BX, BY, BX + BW - 1, BY + BH - 1, down ? K : W);
    fill(&v, BX + 1, BY + 1, BX + BW - 1, BY + BH - 1, D);
    text(&v, BX + 4, BY + 3, BW, "確認", W);
    blit(&v, w, 0, 0, 0);
    canvas_free(&v);
}

int about_main(void)
{
    Window w = XCreateSimpleWindow(dpy, root, 0, 0, AW * scale, AH * scale, 0, 0, pixel[L]);
    XStoreName(dpy, w, "s-x-window");
    const char *title = "シェル情報";
    XChangeProperty(dpy, w, _NET_WM_NAME, UTF8_STRING, 8, PropModeReplace, (const unsigned char *)title, strlen(title));
    XChangeProperty(dpy, w, _NET_WM_WINDOW_TYPE, XA_ATOM, 32, PropModeReplace,
                    (unsigned char *)&_NET_WM_WINDOW_TYPE_DIALOG, 1);
    XSizeHints h = {.flags = PMinSize | PMaxSize, .min_width = AW * scale, .max_width = AW * scale,
                    .min_height = AH * scale, .max_height = AH * scale};
    XSetWMNormalHints(dpy, w, &h);
    XClassHint ch = {"about", "S-x-window"};
    XSetClassHint(dpy, w, &ch);
    XSetWMProtocols(dpy, w, &WM_DELETE_WINDOW, 1);
    XDefineCursor(dpy, w, cursor_arrow);
    XSelectInput(dpy, w, ExposureMask | ButtonPressMask | ButtonReleaseMask | KeyPressMask);
    XMapWindow(dpy, w);
    bool down = false;
    for (;;) {
        XEvent e;
        XNextEvent(dpy, &e);
        if (e.type == Expose && !e.xexpose.count) draw(w, down);
        if (e.type == ClientMessage && e.xclient.message_type == WM_PROTOCOLS && e.xclient.format == 32 &&
            (Atom)e.xclient.data.l[0] == WM_DELETE_WINDOW) break;
        if (e.type == KeyPress) {
            KeySym k = XLookupKeysym(&e.xkey, 0);
            if (k == XK_Return || k == XK_Escape || k == XK_space) break;
        }
        if ((e.type == ButtonPress || e.type == ButtonRelease) && e.xbutton.button == Button1) {
            int x = e.xbutton.x / scale, y = e.xbutton.y / scale;
            bool in = x >= BX && x <= BX + BW && y >= BY && y <= BY + BH;
            if (e.type == ButtonRelease && down && in) break;
            down = e.type == ButtonPress && in;
            draw(w, down);
        }
    }
    XCloseDisplay(dpy);
    return 0;
}
