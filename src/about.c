/* 「シェル情報」のダイアログ */
#include "sxw.h"
#include <X11/keysym.h>
#include <stdio.h>
#include <sys/utsname.h>

#define AW 226
#define AH 130

static const Rect ok = {184, 108, 33, 17};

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
    app_button(&v, &ok, "確認", down);
    blit(&v, w, 0, 0, 0);
    canvas_free(&v);
}

int about_main(void)
{
    Window w = app_window("about", "シェル情報", AW, AH, APP_DIALOG);
    XMapWindow(dpy, w);
    bool down = false;
    for (;;) {
        XEvent e;
        if (!app_event(&e, -1)) continue;
        if (e.type == Expose && !e.xexpose.count) draw(w, down);
        if (app_closed(&e)) break;
        if (e.type == KeyPress) {
            KeySym k = XLookupKeysym(&e.xkey, 0);
            if (k == XK_Return || k == XK_Escape || k == XK_space) break;
        }
        if ((e.type == ButtonPress || e.type == ButtonRelease) && e.xbutton.button == Button1) {
            bool in = app_in(&ok, e.xbutton.x, e.xbutton.y);
            if (e.type == ButtonRelease && down && in) break;
            down = e.type == ButtonPress && in;
            draw(w, down);
        }
    }
    XCloseDisplay(dpy);
    return 0;
}
