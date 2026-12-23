/* 「画面状態の記憶」と「スタート画面設定」のダイアログ */
#include "sxw.h"
#include <X11/keysym.h>
#include <stdio.h>

#define SW 226
#define SH 67

static const Rect yes = {142, 4, 34, 26}, no = {184, 4, 36, 26};
static const Rect button[] = {{145, 48, 31, 18}, {187, 48, 31, 18}, {16, 48, 100, 18}};
static const char *const label[] = {"設定", "取消", "現在の画面を登録"};

static void draw(Window w, const char *what, bool on, int nbuttons, int down)
{
    Canvas v = canvas_new(SW, SH, L);
    app_text(&v, 16, 18, what);
    app_text(&v, 146, 6, "する");
    app_text(&v, 185, 6, "しない");
    app_switch(&v, 143, 20, on);
    app_switch(&v, 186, 20, !on);
    for (int i = 0; i < nbuttons; i++) app_button(&v, &button[i], label[i], i == down);
    blit(&v, w, 0, 0, 0);
    canvas_free(&v);
}

static int dialog(const char *name, const char *title, const char *what, bool start)
{
    bool always, at_exit;
    session_settings(&always, &at_exit);
    bool on = start ? at_exit : always;
    int nbuttons = start ? 3 : 2, down = -1, held = -1;
    Window w = app_window(name, title, SW, SH, APP_DIALOG);
    XMapWindow(dpy, w);
    for (;;) {
        XEvent e;
        int act = -1;
        if (!app_event(&e, -1)) continue;
        if (app_closed(&e)) break;
        /* ほかのアプリが送ったキーやクリックでは、設定を変えたり、画面を登録したりしない */
        if (e.xany.send_event && (e.type == KeyPress || e.type == ButtonPress || e.type == ButtonRelease || e.type == MotionNotify))
            continue;
        if (e.type == Expose && !e.xexpose.count) draw(w, what, on, nbuttons, down);
        if (e.type == KeyPress) {
            KeySym k = XLookupKeysym(&e.xkey, 0);
            if (k == XK_Return || k == XK_KP_Enter) act = 0;
            if (k == XK_Escape) act = 1;
            if (k == XK_Left || k == XK_Right || k == XK_space) draw(w, what, on = !on, nbuttons, down);
        }
        if (e.type == ButtonPress && e.xbutton.button == Button1) {
            if (app_in(&yes, e.xbutton.x, e.xbutton.y)) on = true;
            if (app_in(&no, e.xbutton.x, e.xbutton.y)) on = false;
            for (int i = 0; i < nbuttons; i++)
                if (app_in(&button[i], e.xbutton.x, e.xbutton.y)) held = i;
            draw(w, what, on, nbuttons, down = held);
        }
        if (e.type == MotionNotify && held >= 0) {
            int now = app_in(&button[held], e.xmotion.x, e.xmotion.y) ? held : -1;
            if (now != down) draw(w, what, on, nbuttons, down = now);
        }
        if (e.type == ButtonRelease && e.xbutton.button == Button1 && held >= 0) {
            if (app_in(&button[held], e.xbutton.x, e.xbutton.y)) act = held;
            draw(w, what, on, nbuttons, held = down = -1);
        }
        if (act < 0) continue;
        if (act == 0) {
            session_settings(&always, &at_exit);  /* もう一方のダイアログで変えた設定を戻さないように、読み直す */
            if (!session_set(start ? always : on, start ? on : at_exit)) {
                perror("s-x-window: 設定を保存できない");
                draw(w, what = "保存できなかった", on, nbuttons, down);
                continue;
            }
        }
        const int asked = act == 2 ? session_ask(w) : 1;
        if (asked != 1) {
            draw(w, what = asked ? "返事がない" : "登録できなかった", on, nbuttons, down);
            continue;
        }
        break;
    }
    XCloseDisplay(dpy);
    return 0;
}

int screenstate_main(void) { return dialog("screenstate", "画面状態の記憶", "常時画面状態を記憶", false); }
int startscreen_main(void) { return dialog("startscreen", "スタート画面設定", "終了時の画面を登録", true); }
