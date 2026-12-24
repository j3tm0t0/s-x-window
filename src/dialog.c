/* 付属アプリのダイアログとメニュー、ほかのプログラムの起動 */
#define _GNU_SOURCE
#include "sxw.h"
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define PITCH 16
#define MAX_LINES 12
#define MAX_BUTTONS 4

/* 答えを待つダイアログ。f があれば入力欄を付ける。押したボタンの番号を返す。取り消したら最後のボタン。
   待っている間は、親のウィンドウの操作を受け付けない */
int app_ask(Window parent, const char *title, const char *msg, Field *f, const char *const *buttons, void (*redraw)(void))
{
    const char *line[MAX_LINES + 1] = {msg}, *end = msg + strlen(msg);
    int lines = 0, nb = 0, w = f ? 300 : 200, bw = 0;
    while (nb < MAX_BUTTONS && buttons[nb]) bw += text_width(buttons[nb++]) + 18;
    while (lines < MAX_LINES && line[lines] < end) {
        line[lines + 1] = app_wrap(line[lines], end, 300);
        char one[1024];
        size_t n = line[lines + 1] - line[lines];
        if (n >= sizeof one) n = sizeof one - 1;
        memcpy(one, line[lines], n);
        one[n] = 0;
        if (text_width(one) + 32 > w) w = text_width(one) + 32;
        lines++;
    }
    if (bw + 24 > w) w = bw + 24;
    int h = 14 + PITCH * lines + (f ? 26 : 0) + 34;
    Rect field = {16, 14 + PITCH * lines, w - 32, 18}, r[MAX_BUTTONS];
    for (int i = nb - 1, x = w - 10; i >= 0; i--) {
        int each = text_width(buttons[i]) + 12;
        r[i] = (Rect){x -= each, h - 26, each, 18};
        x -= 6;
    }
    Window win = app_window("dialog", title, w, h, APP_DIALOG);
    XSetTransientForHint(dpy, win, parent);
    XChangeProperty(dpy, win, _NET_WM_STATE, XInternAtom(dpy, "ATOM", False), 32, PropModeReplace,
                    (unsigned char *)&_NET_WM_STATE_MODAL, 1);
    XMapWindow(dpy, win);
    if (f) app_input(win);
    int held = -1, down = -1, got = -1;
    bool resized = false, shut = false;
    XEvent later;
    while (got < 0) {
        XEvent e;
        bool draw = false;
        if (!app_event(&e, -1) || app_clipboard(&e)) continue;
        if (e.xany.window != win) {
            if (e.type == Expose && !e.xexpose.count && redraw) redraw();
            if (e.type == ConfigureNotify) resized = true;
            if (app_closed(&e)) {  /* 親も閉じる。取り消したことにして、親の処理に渡す */
                shut = true;
                later = e;
                got = nb - 1;
            }
            continue;
        }
        if (app_closed(&e)) got = nb - 1;
        if (e.type == Expose && !e.xexpose.count) draw = true;
        if (e.type == KeyPress) {
            KeySym k = XLookupKeysym(&e.xkey, 0);
            if (k == XK_Escape) got = nb - 1;
            else if (k == XK_Return || k == XK_KP_Enter) got = 0;
            else if (f) draw = field_key(f, win, &e);
        }
        if (e.type == ButtonPress && e.xbutton.button == Button1) {
            for (int i = 0; i < nb; i++)
                if (app_in(&r[i], e.xbutton.x, e.xbutton.y)) held = down = i;
            if (f && app_in(&field, e.xbutton.x, e.xbutton.y)) field_press(f, &field, e.xbutton.x);
            draw = true;
        }
        if (e.type == MotionNotify && held >= 0) {
            int now = app_in(&r[held], e.xmotion.x, e.xmotion.y) ? held : -1;
            draw = now != down;
            down = now;
        }
        if (e.type == ButtonRelease && e.xbutton.button == Button1 && held >= 0) {
            if (app_in(&r[held], e.xbutton.x, e.xbutton.y)) got = held;
            held = down = -1;
            draw = true;
        }
        if (!draw) continue;
        Canvas v = canvas_new(w, h, L);
        for (int i = 0; i < lines; i++) app_line(&v, 16, 12 + PITCH * i, line[i], line[i + 1], K);
        if (f) field_draw(&v, &field, f, true);
        for (int i = 0; i < nb; i++) app_button(&v, &r[i], buttons[i], i == down);
        blit(&v, win, 0, 0, 0);
        canvas_free(&v);
    }
    if (f) app_input(parent);
    app_hand_over(win, parent);
    XDestroyWindow(dpy, win);
    if (shut) XPutBackEvent(dpy, &later);
    if (resized) {  /* 開いている間に親の大きさが変わった。親の処理に気づかせる */
        XEvent again = {.xclient = {.type = ClientMessage, .window = parent, .format = 32,
                                    .message_type = XInternAtom(dpy, "_SXW_RESIZED", False)}};
        XSendEvent(dpy, parent, False, NoEventMask, &again);
    }
    return got;
}

void app_tell(Window parent, const char *title, const char *msg, void (*redraw)(void))
{
    app_ask(parent, title, msg, NULL, (const char *const[]){"確認", NULL}, redraw);
}

/* 押した位置にメニューを開き、選ばれた項目を返す。選ばなければ NULL */
const MenuItem *app_menu(const Menu *m, const XEvent *e)
{
    XEvent later[64];
    int n = 0;
    last_time = e->xbutton.time;
    menu_open(m, e->xbutton.x_root, e->xbutton.y_root);
    const MenuItem *it = NULL;
    while (menu_active()) {
        XEvent v;
        menu_tick();
        if (!app_event(&v, menu_timeout()) || app_clipboard(&v)) continue;
        switch (v.type) {
        case ButtonPress:
            last_time = v.xbutton.time;
            menu_press(v.xbutton.button, v.xbutton.x_root, v.xbutton.y_root);
            break;
        case ButtonRelease:
            last_time = v.xbutton.time;
            it = menu_release(v.xbutton.button, v.xbutton.x_root, v.xbutton.y_root);
            break;
        case MotionNotify: menu_motion(v.xmotion.x_root, v.xmotion.y_root); break;
        case KeyPress: it = menu_key(XLookupKeysym(&v.xkey, 0)); break;
        case KeyRelease: break;
        case Expose: menu_expose(v.xexpose.window); /* fall through */
        default:
            if (n < 64) later[n++] = v;
        }
    }
    while (n > 0) XPutBackEvent(dpy, &later[--n]);
    return it;
}

/* プログラムを起動する。起動できなければ false */
bool app_run(const char *const *argv)
{
    int p[2];
    if (pipe2(p, O_CLOEXEC)) return false;
    pid_t pid = fork();
    if (!pid) {
        setsid();
        pid_t child = fork();  /* 終わるのを待たなくてよいように、孫として動かす */
        if (child > 0) _exit(0);
        if (child < 0) {
            int why = errno;
            while (write(p[1], &why, sizeof why) < 0 && errno == EINTR) {}
            _exit(127);
        }
        close(ConnectionNumber(dpy));
        execvp(argv[0], (char *const *)argv);
        int why = errno;
        while (write(p[1], &why, sizeof why) < 0 && errno == EINTR) {}
        _exit(127);
    }
    close(p[1]);
    int why = pid < 0;
    if (pid > 0) {
        while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
        while (read(p[0], &why, sizeof why) < 0 && errno == EINTR) {}  /* 起動できれば、何も届かずに閉じる */
    }
    close(p[0]);
    return !why;
}
