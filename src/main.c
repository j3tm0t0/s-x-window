/* s-x-window: SX-Window の見た目と操作を再現するウィンドウマネージャ */
#include "sxw.h"
#include <X11/extensions/shape.h>
#include <X11/Xatom.h>
#include <X11/Xproto.h>
#include <X11/extensions/Xrandr.h>
#include <errno.h>
#include <fcntl.h>
#include <locale.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/signalfd.h>
#include <sys/wait.h>
#include <unistd.h>

Display *dpy;
Window root, no_focus;
int screen, scale = 1;
Client *clients, *active;
Time last_time = CurrentTime;
static Time owned_since;  /* WM_Sn の持ち主になった時刻 */

Atom WM_PROTOCOLS, WM_DELETE_WINDOW, WM_TAKE_FOCUS, WM_STATE, UTF8_STRING, _NET_WM_NAME, _NET_WM_WINDOW_TYPE,
    _NET_WM_STATE, _NET_WM_STATE_MODAL, _NET_WM_WINDOW_TYPE_NORMAL, _NET_WM_WINDOW_TYPE_UTILITY,
    _NET_WM_WINDOW_TYPE_TOOLBAR, _NET_WM_WINDOW_TYPE_MENU,
    _NET_WM_WINDOW_TYPE_DIALOG, _NET_WM_WINDOW_TYPE_DOCK, _NET_WM_WINDOW_TYPE_DESKTOP, _NET_WM_WINDOW_TYPE_SPLASH,
    _NET_WM_WINDOW_TYPE_NOTIFICATION, _MOTIF_WM_HINTS, _NET_FRAME_EXTENTS, _SXW_SAVED;

static Rect *monitors;
static int nmonitors, rr_event, shape_event = -1000;
static Window selection_owner;
static bool running = true, restarting;

/* ---- X のエラー ---- */

static int trap_depth;
static bool trapped;

static int on_error(Display *dp, XErrorEvent *e)
{
    if (trap_depth) {
        trapped = true;
        return 0;
    }
    /* アプリが先に消えたときのエラーは、いつでも起こりうる */
    if (e->error_code == BadWindow || e->error_code == BadDrawable ||
        (e->request_code == X_SetInputFocus && e->error_code == BadMatch) ||
        (e->request_code == X_ConfigureWindow && e->error_code == BadMatch))
        return 0;
    char msg[128];
    XGetErrorText(dp, e->error_code, msg, sizeof msg);
    fprintf(stderr, "s-x-window: X error: %s (request %d)\n", msg, e->request_code);
    return 0;
}

void trap_errors(void)
{
    if (!trap_depth++) {
        XSync(dpy, False);
        trapped = false;
    }
}

bool untrap_errors(void)
{
    XSync(dpy, False);
    trap_depth--;
    return trapped;
}

static int on_other_wm(Display *dp, XErrorEvent *e)
{
    (void)dp;
    (void)e;
    fputs("s-x-window: 別のウィンドウマネージャが動いている (-replace で置き換える)\n", stderr);
    exit(1);
}

/* ---- 画面 ---- */

static void read_monitors(void)
{
    int n = 0;
    XRRMonitorInfo *m = XRRGetMonitors(dpy, root, True, &n);
    free(monitors);
    monitors = malloc((n > 0 ? n : 1) * sizeof *monitors);
    if (!monitors) exit(1);
    nmonitors = 0;
    for (int i = 0; i < n; i++)
        if (m[i].width > 0 && m[i].height > 0)
            monitors[nmonitors++] = (Rect){m[i].x, m[i].y, m[i].width, m[i].height};
    if (!nmonitors) monitors[nmonitors++] = (Rect){0, 0, DisplayWidth(dpy, screen), DisplayHeight(dpy, screen)};
    if (m) XRRFreeMonitors(m);
}

/* (x, y) を含むモニター。なければ一番近いもの */
Rect monitor_at(int x, int y)
{
    int best = 0;
    long long near = -1;
    for (int i = 0; i < nmonitors; i++) {
        Rect m = monitors[i];
        long long dx = x < m.x ? m.x - x : x >= m.x + m.w ? x - m.x - m.w + 1 : 0;
        long long dy = y < m.y ? m.y - y : y >= m.y + m.h ? y - m.y - m.h + 1 : 0;
        long long d = dx * dx + dy * dy;
        if (near < 0 || d < near) near = d, best = i;
    }
    return monitors[best];
}

/* 左上が (x, y) で幅 w の枠の上端が、どれかのモニターに keep 画素四方以上見えているか */
bool monitor_shows(int x, int y, int w, int keep)
{
    for (int i = 0; i < nmonitors; i++) {
        Rect m = monitors[i];
        if (x <= m.x + m.w - keep && x + w >= m.x + keep && y >= m.y && y <= m.y + m.h - keep) return true;
    }
    return false;
}

/* 拡大の倍率を決める。Xft.dpi の指定があればそれに合わせ、なければ画面の ppi から求める */
static int auto_scale(void)
{
    int s = 1, width = DisplayWidth(dpy, screen);
    const char *v = XGetDefault(dpy, "Xft", "dpi");
    double dpi = v ? atof(v) : 0;
    /* デスクトップ環境は、高精細の画面でも 96 を入れておくことがある。96 より大きいときだけ従う */
    if (dpi > 96 && dpi <= 960) {
        s = (int)(dpi / 96 + 0.5);
    } else {
        int n = 0;
        XRRMonitorInfo *all = XRRGetMonitors(dpy, root, True, &n), *m = all;
        for (int i = 0; i < n; i++)  /* 並び順は決まっていないので、主なモニターを探す */
            if (all[i].primary) m = &all[i];
        if (n > 0) {
            width = m[0].width;
            /* モニターの寸法が分からなければ、画面全体の寸法を使う */
            int mm = m[0].mwidth > 0 ? m[0].mwidth : n == 1 ? DisplayWidthMM(dpy, screen) : 0;
            double ppi = mm > 0 ? m[0].width * 25.4 / mm : 0;
            if (ppi >= 50 && ppi <= 800) s = (int)(ppi / 110 + 0.5);
        }
        if (all) XRRFreeMonitors(all);
    }
    while (s > 1 && width / s < 640) s--;
    return s < 1 ? 1 : s;
}

/* ---- 起動 ---- */

static void intern_atoms(void)
{
#define A(n) n = XInternAtom(dpy, #n, False)
    A(WM_PROTOCOLS); A(WM_DELETE_WINDOW); A(WM_TAKE_FOCUS); A(WM_STATE); A(UTF8_STRING); A(_NET_WM_NAME);
    A(_NET_WM_WINDOW_TYPE); A(_NET_WM_WINDOW_TYPE_DIALOG); A(_NET_WM_WINDOW_TYPE_DOCK);
    A(_NET_WM_WINDOW_TYPE_DESKTOP); A(_NET_WM_WINDOW_TYPE_SPLASH); A(_NET_WM_WINDOW_TYPE_NOTIFICATION);
    A(_NET_WM_STATE); A(_NET_WM_STATE_MODAL); A(_NET_WM_WINDOW_TYPE_NORMAL); A(_NET_WM_WINDOW_TYPE_UTILITY);
    A(_NET_WM_WINDOW_TYPE_TOOLBAR); A(_NET_WM_WINDOW_TYPE_MENU);
    A(_MOTIF_WM_HINTS); A(_NET_FRAME_EXTENTS); A(_SXW_SAVED);
#undef A
}

static Bool is_time(Display *dp, XEvent *e, XPointer w)
{
    (void)dp;
    return e->type == PropertyNotify && e->xproperty.window == *(Window *)w;
}

/* ICCCM の WM_Sn を取る。前のウィンドウマネージャがいれば、終わるまで待つ */
/* サーバーの現在時刻。時刻のないイベントからフォーカスを移すときに使う。
   古い時刻の XSetInputFocus は、サーバーがエラーを出さずに無視するため */
Time server_time(void)
{
    XEvent ev;
    XChangeProperty(dpy, selection_owner, XA_WM_NAME, XA_STRING, 8, PropModeReplace, (unsigned char *)"s-x-window", 10);
    XIfEvent(dpy, &ev, is_time, (XPointer)&selection_owner);
    return ev.xproperty.time;
}

static void take_selection(bool replace)
{
    char name[16];
    snprintf(name, sizeof name, "WM_S%d", screen);
    Atom sel = XInternAtom(dpy, name, False);
    Window old = XGetSelectionOwner(dpy, sel);
    if (old && !replace) on_other_wm(dpy, NULL);
    selection_owner = XCreateSimpleWindow(dpy, root, -10, -10, 1, 1, 0, 0, 0);
    XSelectInput(dpy, selection_owner, PropertyChangeMask);
    last_time = server_time();
    XEvent ev;
    if (old) {
        trap_errors();
        XSelectInput(dpy, old, StructureNotifyMask);
        if (untrap_errors()) old = None;
    }
    owned_since = last_time;
    XSetSelectionOwner(dpy, sel, selection_owner, owned_since);
    if (XGetSelectionOwner(dpy, sel) != selection_owner) on_other_wm(dpy, NULL);
    for (int i = 0; old; i++) {
        if (XCheckTypedWindowEvent(dpy, old, DestroyNotify, &ev)) break;
        if (i == 100) {
            fputs("s-x-window: 前のウィンドウマネージャが終わらない\n", stderr);
            exit(1);
        }
        usleep(50000);
    }
    XEvent m = {.xclient = {.type = ClientMessage, .window = root, .message_type = XInternAtom(dpy, "MANAGER", False),
                            .format = 32}};
    m.xclient.data.l[0] = last_time;
    m.xclient.data.l[1] = sel;
    m.xclient.data.l[2] = selection_owner;
    XSendEvent(dpy, root, False, StructureNotifyMask, &m);
}

static void manage_existing(void)
{
    Window r, p, focus, *kids = NULL;
    unsigned int n = 0, popups = 0;
    int revert;
    XGrabServer(dpy);  /* 調べてから親を替えるまでの間に、アプリが自分で隠すと見分けられなくなる */
    XGetInputFocus(dpy, &focus, &revert);
    XQueryTree(dpy, root, &r, &p, &kids, &n);
    for (unsigned int i = 0; i < n; i++) {
        XWindowAttributes a;
        Window w = kids[i];
        bool popup = w != launcher && XGetWindowAttributes(dpy, w, &a) && a.override_redirect && a.class == InputOutput &&
                     a.map_state == IsViewable;
        client_manage(w, true);
        /* 開いているメニューなど。どれかのウィンドウより前にあったものは、枠よりも前に出し直す */
        if (popup && clients) kids[popups++] = w;
    }
    client_adopted(focus);
    trap_errors();
    for (unsigned int i = 0; i < popups; i++) XRaiseWindow(dpy, kids[i]);
    untrap_errors();
    XUngrabServer(dpy);
    if (kids) XFree(kids);
}

/* ---- イベント ---- */

static void note_time(const XEvent *e)
{
    Time t = CurrentTime;
    switch (e->type) {
    case ButtonPress: case ButtonRelease: t = e->xbutton.time; break;
    case MotionNotify: t = e->xmotion.time; break;
    case KeyPress: case KeyRelease: t = e->xkey.time; break;
    case PropertyNotify: t = e->xproperty.time; break;
    }
    if (t != CurrentTime) last_time = t;
}

static Window menu_client;  /* 枠のメニューを開いたウィンドウ */

/* メニューを開いたウィンドウがなくなったら、メニューも閉じる。同じ ID が別のアプリに使われることがある */
void window_menu_gone(const Client *c)
{
    if (menu_client != c->win) return;
    menu_client = None;
    menu_close();
}

static void run_item(const MenuItem *it)
{
    Client *c = menu_client ? client_by_window(menu_client) : NULL;
    if (c && client_blocked(c)) {  /* メニューを開いた後で、モーダルなウィンドウが開いた */
        client_raise(c);
        return;
    }
    switch (it->act) {
    case ACT_EXEC: spawn(it->cmd); break;
    case ACT_ABOUT: {
        char cmd[64];
        snprintf(cmd, sizeof cmd, "exec \"$SXW_SELF\" -scale %d -about", scale);
        spawn(cmd);
        break;
    }
    case ACT_CLOSE_ALL: client_close_all(); break;
    case ACT_RESTART: restarting = true; running = false; break;
    case ACT_QUIT: running = false; break;
    case ACT_ARRANGE: client_arrange(); break;
    case ACT_MAXIMIZE: if (c) client_toggle_maximize(c); break;
    case ACT_CLOSE: if (c) client_close(c); break;
    case ACT_SEPARATOR: case ACT_DISABLED: break;
    }
}

static void on_button_press(XButtonEvent *e)
{
    if (menu_active()) {
        if (e->button <= Button3) menu_press(e->button, e->x_root, e->y_root);
        return;
    }
    if (drag_active()) {
        if (e->button == Button2 || e->button == Button3) drag_cancel();
        return;
    }
    if (e->window == launcher || e->window == root) {
        menu_client = None;
        desktop_press(e);
        return;
    }
    Client *c = client_by_window(e->window);
    if (!c) {
        XAllowEvents(dpy, ReplayPointer, e->time);  /* 管理をやめたウィンドウのグラブで届いたとき、固まらないように */
        return;
    }
    if (e->button != Button1 || e->subwindow || frame_part(c, e->x, e->y) != PART_SIZE) drag_forget_click();
    if (e->subwindow == c->win) {  /* アクティブでないウィンドウの中身。前に出してから、アプリにも渡す */
        bool wheel = e->button >= 4 && e->button <= 7;
        if (!wheel) client_raise(c);
        /* モーダルなウィンドウが代わりに前に出たときは、クリックを捨てる */
        XAllowEvents(dpy, (c == active || (wheel && !client_blocked(c))) ? ReplayPointer : AsyncPointer, e->time);
        return;
    }
    XAllowEvents(dpy, AsyncPointer, e->time);
    if (e->button == Button3 && !e->subwindow) {  /* アプリが受け取らないボタンは、枠まで届く */
        client_raise(c);
        if (c != active) return;
        menu_client = c->win;
        desktop_window_menu(c, e->x_root, e->y_root);
        return;
    }
    if (e->button != Button1) return;
    bool was_active = c == active;
    client_raise(c);  /* アクティブなときも、アプリがよそへ移したフォーカスを戻す */
    if (c != active) return;  /* モーダルなウィンドウが代わりに前に出た */
    Part part = frame_part(c, e->x, e->y);
    if (part == PART_CLOSE && !was_active) part = PART_TITLE;  /* ボタンはアクティブのときだけ出ている */
    if (part != PART_NONE) drag_start(c, part, e->x_root, e->y_root);
}

/* ICCCM 4.3。WM_Sn の持ち主は、対応する ICCCM の版 (VERSION) を答える */
static bool answer_selection(Window w, Atom target, Atom prop)
{
    Atom version = XInternAtom(dpy, "VERSION", False), targets = XInternAtom(dpy, "TARGETS", False);
    Atom timestamp = XInternAtom(dpy, "TIMESTAMP", False), multiple = XInternAtom(dpy, "MULTIPLE", False);
    long v[4];
    int n;
    if (target == version) {
        v[0] = 2, v[1] = 0, n = 2;
    } else if (target == timestamp) {
        v[0] = owned_since, n = 1;
    } else if (target == targets) {
        v[0] = targets, v[1] = multiple, v[2] = timestamp, v[3] = version, n = 4;
    } else {
        return false;
    }
    trap_errors();
    XChangeProperty(dpy, w, prop, target == targets ? XA_ATOM : XA_INTEGER, 32, PropModeReplace, (unsigned char *)v, n);
    return !untrap_errors();
}

/* MULTIPLE では、変換先とプロパティの組が並んだプロパティを渡される。できなかったものは、プロパティを None にして返す */
static bool answer_multiple(Window w, Atom prop)
{
    Atom type, pair = XInternAtom(dpy, "ATOM_PAIR", False);
    int fmt;
    unsigned long n, left;
    unsigned char *data = NULL;
    trap_errors();
    int got = XGetWindowProperty(dpy, w, prop, 0, 4096, False, pair, &type, &fmt, &n, &left, &data);
    if (untrap_errors() || got != Success || !data) return false;
    bool ok = type == pair && fmt == 32 && n >= 2 && n % 2 == 0 && !left;
    if (ok) {
        long *p = (long *)data;
        for (unsigned long i = 0; i + 1 < n; i += 2)
            if (!p[i + 1] || !answer_selection(w, p[i], p[i + 1])) p[i + 1] = None;
        trap_errors();
        XChangeProperty(dpy, w, prop, pair, 32, PropModeReplace, data, n);
        ok = !untrap_errors();
    }
    XFree(data);
    return ok;
}

static void on_selection_request(const XSelectionRequestEvent *e)
{
    Atom prop = e->property ? e->property : e->target;
    bool ours = e->time == CurrentTime || (int32_t)(uint32_t)(e->time - owned_since) >= 0;  /* 持ち主になる前の時刻なら断る */
    bool multiple = e->target == XInternAtom(dpy, "MULTIPLE", False);
    bool ok = ours && (multiple ? e->property && answer_multiple(e->requestor, prop)
                                : answer_selection(e->requestor, e->target, prop));
    trap_errors();
    XEvent r = {.xselection = {.type = SelectionNotify, .requestor = e->requestor, .selection = e->selection,
                               .target = e->target, .property = ok ? prop : None, .time = e->time}};
    XSendEvent(dpy, e->requestor, False, NoEventMask, &r);
    untrap_errors();
}

static void screen_changed(XEvent *e)
{
    XRRUpdateConfiguration(e);
    read_monitors();
    desktop_place();
    client_screen_changed();
}

static void handle(XEvent *e)
{
    Client *c;
    note_time(e);
    if (e->type == rr_event + RRScreenChangeNotify) {
        screen_changed(e);
        return;
    }
    if (e->type == shape_event + ShapeNotify) {
        const XShapeEvent *s = (const XShapeEvent *)e;
        if ((c = client_by_window(s->window)) && c->win == s->window) {
            if (s->kind == ShapeBounding) c->shaped = s->shaped;
            frame_shape(c);
        }
        return;
    }
    switch (e->type) {
    case MapRequest:
        if ((c = client_by_window(e->xmaprequest.window))) XMapWindow(dpy, c->win);
        else client_manage(e->xmaprequest.window, false);
        break;
    case FocusOut:
        if (e->xfocus.window == no_focus && e->xfocus.mode != NotifyGrab && e->xfocus.mode != NotifyUngrab) {
            client_focus_moved();
            break;
        }
        c = client_by_window(e->xfocus.window);
        if (c && c->win == e->xfocus.window && e->xfocus.detail != NotifyInferior && e->xfocus.mode != NotifyGrab &&
            e->xfocus.mode != NotifyUngrab)
            client_focus_lost(c);
        break;
    case LeaveNotify:  /* 外で何かを押したかもしれない。アプリや背景が受け取ったクリックは、こちらには届かない */
        if (e->xcrossing.mode == NotifyNormal) drag_forget_click();
        break;
    case FocusIn:
        /* フォーカスを持っていた入力欄やポップアップが消えた */
        if (e->xfocus.window == root && (e->xfocus.detail == NotifyPointerRoot || e->xfocus.detail == NotifyDetailNone) &&
            e->xfocus.mode != NotifyGrab && e->xfocus.mode != NotifyUngrab) {
            client_focus_moved();
            break;
        }
        c = client_by_window(e->xfocus.window);
        if (c && c->win == e->xfocus.window && e->xfocus.detail != NotifyPointer && e->xfocus.mode != NotifyGrab &&
            e->xfocus.mode != NotifyUngrab)
            client_focus_gained(c);
        break;
    case ConfigureNotify:  /* xrandr --setmonitor のときは、これだけが届く */
        if (e->xconfigure.window == root && !e->xconfigure.send_event) screen_changed(e);
        break;
    case ConfigureRequest: client_configure_request(&e->xconfigurerequest); break;
    case UnmapNotify:
        c = client_by_window(e->xunmap.window);
        if (!c || c->win != e->xunmap.window) break;
        if (e->xunmap.send_event) {
            client_unmanage(c, true);
        } else if (e->xunmap.event == c->win) {
            /* frame と win の両方で届くので、win のほうだけを数える */
            if (c->ignore_unmap > 0) c->ignore_unmap--;
            else client_unmanage(c, true);
        }
        break;
    case DestroyNotify:
        c = client_by_window(e->xdestroywindow.window);
        if (c && c->win == e->xdestroywindow.window && !e->xany.send_event) client_unmanage(c, false);
        break;
    case ReparentNotify:
        c = client_by_window(e->xreparent.window);
        /* 管理をやめたときの通知が、開き直した後に届くことがある。いまの枠か中身に届いたものだけを見る */
        if (c && c->win == e->xreparent.window && !e->xany.send_event && e->xreparent.parent != c->frame &&
            (e->xreparent.event == c->win || e->xreparent.event == c->frame)) client_unmanage(c, false);
        break;
    case PropertyNotify:
        c = client_by_window(e->xproperty.window);
        if (c && c->win == e->xproperty.window) client_property(c, e->xproperty.atom);
        break;
    case Expose:
        menu_expose(e->xexpose.window);
        desktop_expose(e->xexpose.window);
        c = client_by_window(e->xexpose.window);
        if (c && c->frame == e->xexpose.window && !e->xexpose.count) frame_draw(c);
        break;
    case ButtonPress: on_button_press(&e->xbutton); break;
    case ButtonRelease:
        if (menu_active()) {
            if (e->xbutton.button > Button3) break;
            const MenuItem *it = menu_release(e->xbutton.button, e->xbutton.x_root, e->xbutton.y_root);
            if (it) run_item(it);
            break;
        }
        if (e->xbutton.button == Button1) drag_end(e->xbutton.x_root, e->xbutton.y_root);
        break;
    case MotionNotify:
        /* 続けて届いた移動はまとめる。間に別のイベントがあれば、追い越さない */
        while (XEventsQueued(dpy, QueuedAfterReading)) {
            XEvent next;
            XPeekEvent(dpy, &next);
            if (next.type != MotionNotify) break;
            XNextEvent(dpy, e);
            note_time(e);
        }
        if (menu_active()) menu_motion(e->xmotion.x_root, e->xmotion.y_root);
        else drag_motion(e->xmotion.x_root, e->xmotion.y_root);
        break;
    case MappingNotify: XRefreshKeyboardMapping(&e->xmapping); break;
    case SelectionRequest: on_selection_request(&e->xselectionrequest); break;
    case SelectionClear:
        if (e->xselectionclear.window == selection_owner) running = false;  /* 置き換えられた */
        break;
    }
}

static void usage(FILE *f)
{
    fputs("使い方: s-x-window [-display 名前] [-scale 倍率] [-replace] [-version]\n", f);
}

int main(int argc, char **argv)
{
    const char *display = NULL;
    bool replace = false, about = false;
    int want_scale = 0;
    setlocale(LC_ALL, "");
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (a[0] == '-' && a[1] == '-') a++;
        if (!strcmp(a, "-display") && i + 1 < argc) display = argv[++i];
        else if (!strcmp(a, "-scale") && i + 1 < argc) {
            want_scale = atoi(argv[++i]);
            if (want_scale < 1 || want_scale > 8) {
                fputs("s-x-window: 倍率は 1 から 8 で指定する\n", stderr);
                return 2;
            }
        } else if (!strcmp(a, "-replace")) replace = true;
        else if (!strcmp(a, "-about")) about = true;  /* メニューの「シェル情報」から使う */
        else if (!strcmp(a, "-version")) return puts("s-x-window " VERSION), 0;
        else if (!strcmp(a, "-help")) return usage(stdout), 0;
        else return usage(stderr), 2;
    }
    if (!(dpy = XOpenDisplay(display))) {
        fputs("s-x-window: X サーバーに接続できない\n", stderr);
        return 1;
    }
    /* メニューから起動するアプリのため。Wayland のセッションの中で動いていても、こちらの画面に開かせる */
    setenv("DISPLAY", DisplayString(dpy), 1);
    setenv("GDK_BACKEND", "x11", 1);
    setenv("QT_QPA_PLATFORM", "xcb", 1);
    unsetenv("WAYLAND_DISPLAY");
    screen = DefaultScreen(dpy);
    root = DefaultRootWindow(dpy);
    XSetErrorHandler(on_error);
    intern_atoms();
    scale = want_scale ? want_scale : auto_scale();
    if (about) {
        draw_init();
        return about_main();
    }
    fcntl(ConnectionNumber(dpy), F_SETFD, FD_CLOEXEC);
    char self[4096];
    ssize_t len = readlink("/proc/self/exe", self, sizeof self - 1);
    if (len > 0) {
        self[len] = 0;
        char *gone = strstr(self, " (deleted)");  /* 入れ替えた新しい実行ファイルを使う */
        if (gone && !gone[10]) *gone = 0;
    } else snprintf(self, sizeof self, "%s", argv[0]);
    setenv("SXW_SELF", self, 1);

    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGINT);
    sigaddset(&set, SIGTERM);
    sigaddset(&set, SIGHUP);
    sigaddset(&set, SIGCHLD);
    sigprocmask(SIG_BLOCK, &set, NULL);
    int sfd = signalfd(-1, &set, SFD_CLOEXEC | SFD_NONBLOCK);
    if (sfd < 0) {
        perror("s-x-window: signalfd");
        return 1;
    }

    take_selection(replace);
    XSetErrorHandler(on_other_wm);
    XSelectInput(dpy, root, SubstructureRedirectMask | SubstructureNotifyMask | StructureNotifyMask |
                                PropertyChangeMask | FocusChangeMask);
    XSync(dpy, False);
    XSetErrorHandler(on_error);

    int rr_error;
    int shape_error;
    if (!XShapeQueryExtension(dpy, &shape_event, &shape_error)) shape_event = -1000;
    if (XRRQueryExtension(dpy, &rr_event, &rr_error)) XRRSelectInput(dpy, root, RRScreenChangeNotifyMask);
    else rr_event = -1000;
    read_monitors();
    draw_init();
    XDefineCursor(dpy, root, cursor_arrow);
    /* root にフォーカスを置くと、ポインタの下のアプリにキー入力が届いてしまう */
    no_focus = XCreateWindow(dpy, root, -10, -10, 1, 1, 0, 0, InputOnly, CopyFromParent, CWOverrideRedirect,
                             &(XSetWindowAttributes){.override_redirect = True});
    XSelectInput(dpy, no_focus, FocusChangeMask);
    XMapWindow(dpy, no_focus);
    desktop_init();
    manage_existing();

    struct pollfd fds[2] = {{.fd = ConnectionNumber(dpy), .events = POLLIN}, {.fd = sfd, .events = POLLIN}};
    while (running) {
        /* イベントが途切れなくても終了のシグナルを見るように、ときどき抜ける */
        for (int n = 0; n < 100 && running && XPending(dpy); n++) {
            XEvent e;
            XNextEvent(dpy, &e);
            handle(&e);
        }
        if (!running) break;
        if (poll(fds, 2, XPending(dpy) ? 0 : menu_timeout()) < 0 && errno != EINTR) break;
        menu_tick();
        struct signalfd_siginfo si;
        while (read(sfd, &si, sizeof si) == sizeof si) {
            if (si.ssi_signo == SIGCHLD) while (waitpid(-1, NULL, WNOHANG) > 0);
            else running = false;
        }
    }
    menu_close();
    drag_cancel();
    /* 戻している途中でアプリが位置や親を変えると、その要求が失われるか、ウィンドウを奪い返してしまう */
    XGrabServer(dpy);
    XSync(dpy, False);
    XEvent late;
    while (XCheckTypedEvent(dpy, ConfigureRequest, &late)) {
        Client *c = client_by_window(late.xconfigurerequest.window);
        if (!c || !client_moved_away(c)) client_configure_request(&late.xconfigurerequest);
    }
    client_release_all(restarting);
    desktop_tini();
    XSelectInput(dpy, root, NoEventMask);
    XDestroyWindow(dpy, selection_owner);  /* 次のウィンドウマネージャは、これが消えるのを待っている */
    XSync(dpy, False);
    /* 終わる間に開こうとしたウィンドウ。ここで表示しておけば、次のウィンドウマネージャが見つける */
    trap_errors();
    while (XCheckTypedEvent(dpy, MapRequest, &late)) XMapWindow(dpy, late.xmaprequest.window);
    untrap_errors();
    XUngrabServer(dpy);
    XCloseDisplay(dpy);
    if (restarting) {
        sigprocmask(SIG_UNBLOCK, &set, NULL);
        execvp(self, argv);
        execv("/proc/self/exe", argv);  /* 実行ファイルが消されていても、いま動いているものを使える */
        perror("s-x-window");
        return 1;
    }
    return 0;
}
