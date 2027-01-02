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
int screen, scale = 1, screen_w, screen_h;
Client *clients, *active;
Time last_time = CurrentTime;
static Time owned_since;  /* WM_Sn の持ち主になった時刻 */

#define X(n) Atom n;
ATOMS(X)
#undef X

static Rect *monitors;
static Atom *names;  /* モニターの名前。monitors と同じ順 */
static int nmonitors, rr_event, shape_event = -1000;
static Window selection_owner;
static bool running = true, restarting, replaced;
#ifndef SXW_WAYLAND
static bool fit_scale;  /* 倍率の指定がなく、画面に合わせる */
#endif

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
    screen_w = DisplayWidth(dpy, screen);
    screen_h = DisplayHeight(dpy, screen);
    int n = 0;
    XRRMonitorInfo *m = XRRGetMonitors(dpy, root, True, &n);
    free(monitors);
    free(names);
    monitors = malloc((n > 0 ? n : 1) * sizeof *monitors);
    names = calloc(n > 0 ? n : 1, sizeof *names);
    if (!monitors || !names) exit(1);
    nmonitors = 0;
    for (int i = 0; i < n; i++)
        if (m[i].width > 0 && m[i].height > 0)
            names[nmonitors] = m[i].name, monitors[nmonitors++] = (Rect){m[i].x, m[i].y, m[i].width, m[i].height};
    if (!nmonitors) monitors[nmonitors++] = (Rect){0, 0, DisplayWidth(dpy, screen), DisplayHeight(dpy, screen)};
    if (m) XRRFreeMonitors(m);
}

/* (x, y) を含むモニター。なければ一番近いもの */
/* r にあるモニターの名前。なければ None */
Atom monitor_name(Rect r)
{
    for (int i = 0; i < nmonitors; i++)
        if (!memcmp(&monitors[i], &r, sizeof r)) return names[i];
    return None;
}

/* name のモニターが、いまもつながっているか */
bool monitor_named(Atom name, Rect *r)
{
    for (int i = 0; name && i < nmonitors; i++)
        if (names[i] == name) return *r = monitors[i], true;
    return false;
}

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

#ifndef SXW_WAYLAND
/* 拡大の倍率を決める。Xft.dpi の指定があればそれに合わせ、なければ画面の ppi から求める */
static int auto_scale(void)
{
    int s = 1, width = DisplayWidth(dpy, screen), n = 0;
    double dpi = xft_dpi();
    XRRMonitorInfo *all = XRRGetMonitors(dpy, root, True, &n), *m = all;
    for (int i = 0; i < n; i++)  /* 並び順は決まっていないので、主なモニターを探す */
        if (all[i].primary) m = &all[i];
    if (n > 0) width = m->width;
    /* デスクトップ環境は、高精細の画面でも 96 を入れておくことがある。96 より大きいときだけ従う */
    if (dpi > 96 && dpi <= 960) {
        s = (int)(dpi / 96 + 0.5);
    } else if (n > 0) {
        /* モニターの寸法が分からなければ、画面全体の寸法を使う */
        int mm = m->mwidth > 0 ? m->mwidth : n == 1 ? DisplayWidthMM(dpy, screen) : 0;
        double ppi = mm > 0 ? m->width * 25.4 / mm : 0;
        if (ppi >= 50 && ppi <= 800) s = (int)(ppi / 110 + 0.5);
    }
    if (all) XRRFreeMonitors(all);
    while (s > 1 && width / s < 640) s--;
    return s < 1 ? 1 : s;
}
#endif

/* ---- 起動 ---- */

static void intern_atoms(void)
{
#define X(n) n = XInternAtom(dpy, #n, False);
    ATOMS(X)
#undef X
}

static Bool is_change(Display *dp, XEvent *e, XPointer unused)
{
    (void)dp, (void)unused;
    return e->type == UnmapNotify || e->type == ConfigureRequest;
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

/* ほかのウィンドウマネージャと入れ替わったら true */
static bool take_selection(bool replace)
{
    char name[16];
    snprintf(name, sizeof name, "WM_S%d", screen);
    Atom sel = XInternAtom(dpy, name, False);
    Window old = XGetSelectionOwner(dpy, sel);
    const bool took_over = old != None;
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
    return took_over;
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
        bool popup = !desktop_owns(w) && XGetWindowAttributes(dpy, w, &a) && a.override_redirect && a.class == InputOutput &&
                     a.map_state == IsViewable;
        client_manage(w, true);
        /* 開いているメニューなど。どれかのウィンドウより前にあったものは、枠よりも前に出し直す */
        if (popup && clients) kids[popups++] = w;
    }
    ewmh_adopted();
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

void window_menu(Client *c, int rx, int ry, bool keys)
{
    menu_client = c->win;
    desktop_window_menu(c, rx, ry, keys);
}

void restart(void)
{
    restarting = true;
    running = false;
}

/* 左ボタン (タッチでは指) の長押し。動かさずに HOLD_MS たったら、右クリックと同じメニューを開く */
#define HOLD_MS 600
static struct {
    Window frame;       /* 枠。左端のアイコンと背景では None */
    XButtonEvent e;
    long long until;    /* 0 なら待っていない */
} hold;

/* 長押しを待つのをやめる */
void hold_cancel(void)
{
    hold.until = 0;
}

static void hold_start(const XButtonEvent *e, Window frame)
{
    hold.frame = frame;
    hold.e = *e;
    hold.until = now_ms() + HOLD_MS;
}

static void hold_motion(int rx, int ry)
{
    if (abs(rx - hold.e.x_root) > SLOP * scale || abs(ry - hold.e.y_root) > SLOP * scale) hold.until = 0;
}

static int hold_timeout(void)
{
    if (!hold.until) return -1;
    long long t = hold.until - now_ms();
    return t > 0 ? (int)t : 0;
}

static void hold_tick(void)
{
    if (!hold.until || now_ms() < hold.until) return;
    hold.until = 0;
    if (menu_active()) return;
    if (hold.frame) {
        Client *c = client_by_window(hold.frame);
        if (!c || c != active || (drag_active() && !drag_still())) return;
        drag_cancel();
        if (client_blocked(c)) {  /* 押している間に、モーダルなウィンドウがアクティブにならずに開いた */
            client_raise(c);
            return;
        }
        window_menu(c, hold.e.x_root, hold.e.y_root, false);
    } else if (!drag_active()) {  /* 押している間に、キーで移動やサイズ変更を始めることがある */
        hold.e.button = Button3;
        menu_client = None;
        desktop_press(&hold.e);
    }
    if (menu_active()) menu_hold();
}

static void run_item(const MenuItem *it)
{
    Client *c = menu_client ? client_by_window(menu_client) : NULL;
    if (c && client_blocked(c)) {  /* メニューを開いた後で、モーダルなウィンドウが開いた */
        client_raise(c);
        return;
    }
    if (it->act != ACT_END) session_goes_on();
    switch (it->act) {
    case ACT_EXEC: spawn(it->cmd); break;
    case ACT_END:  /* パソコンを再起動するか、電源を切る */
        session_ending();
        session_ending_by(spawn(it->cmd));
        break;
    case ACT_ABOUT: {
        char cmd[64];
        snprintf(cmd, sizeof cmd, "exec \"$SXW_SELF\" -scale %d -app about", scale);
        spawn(cmd);
        break;
    }
    case ACT_CLOSE_ALL: client_close_all(); break;
    case ACT_RESTART: restart(); break;
    case ACT_QUIT: desktop_quit_menu(); break;
    case ACT_LOGOUT: running = false; break;
    case ACT_SUSPEND: power_suspend(); break;
    case ACT_ARRANGE: client_arrange(); break;
    case ACT_TILE: client_tile(); break;
    case ACT_MAXIMIZE: if (c) client_fill(c, (Fill)it->win, NULL); break;
    case ACT_HIDE: if (c) client_hide(c); break;
    case ACT_CLOSE: if (c) client_close(c, last_time); break;
    case ACT_WINDOW:  /* 隠したものを出す */
        if ((c = client_by_window(it->win))) client_raise(c);
        break;
    case ACT_SEPARATOR: case ACT_DISABLED: break;
    }
}

static void on_button_press(XButtonEvent *e)
{
    hold.until = 0;
    if (menu_active()) {
        if (e->button <= Button5) menu_press(e->button, e->x_root, e->y_root);
        return;
    }
    if (drag_active()) {
        if (e->button == Button2 || e->button == Button3) drag_cancel();
        return;
    }
    if (desktop_owns(e->window) || e->window == root) {
        menu_client = None;
        desktop_press(e);
        if (e->button == Button1 && !e->subwindow && e->window != tray) hold_start(e, None);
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
        window_menu(c, e->x_root, e->y_root, false);
        return;
    }
    if (e->button != Button1) return;
    bool was_active = c == active;
    client_raise(c);  /* アクティブなときも、アプリがよそへ移したフォーカスを戻す */
    if (c != active) return;  /* モーダルなウィンドウが代わりに前に出た */
    Part part = frame_part(c, e->x, e->y);
    if (part == PART_CLOSE && !was_active) part = PART_TITLE;  /* ボタンはアクティブのときだけ出ている */
    if (!e->subwindow && (part == PART_TITLE || part == PART_NONE)) hold_start(e, c->frame);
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
    menu_close();  /* 画面の外に残ると、閉じるまで何も操作できない */
    keys_menu_closed(NULL);
    desktop_place();
    client_screen_changed();
    ewmh_geometry();
    /* 外部モニターなどで倍率が変わるときは、起動し直して描き直す */
#ifndef SXW_WAYLAND
    if (fit_scale && auto_scale() != scale) restart();
#endif
}

static void handle(XEvent *e)
{
    Client *c;
    note_time(e);
    if (e->type == rr_event + RRScreenChangeNotify || e->type == rr_event + RRNotify) {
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
        c = client_by_window(e->xmaprequest.window);
        if (c && !client_shown(c)) client_raise(c);  /* アプリが、隠したウィンドウや、別の画面のウィンドウを出そうとした */
        else if (c) XMapWindow(dpy, c->win);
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
        else if (e->xconfigure.event == root && e->xconfigure.override_redirect) volume_raise_over(e->xconfigure.window);
        break;
    case ConfigureRequest: client_configure_request(&e->xconfigurerequest); break;
    case MapNotify:  /* アプリが開いたメニューなどより、音量の表示を前に出す。前に出し直したときは ConfigureNotify */
        if (e->xmap.event == root && e->xmap.override_redirect) volume_raise_over(e->xmap.window);
        break;
    case UnmapNotify:
        c = client_by_window(e->xunmap.window);
        if (!c || c->win != e->xunmap.window) break;
        if (e->xunmap.from_configure && !e->xunmap.send_event) {
            /* 属性 win_gravity が UnmapGravity だと、枠の大きさを変えたときにサーバーが隠す */
            if (e->xunmap.event == c->win && !client_moved_away(c)) {
                XMapWindow(dpy, c->win);
                client_focus_moved();  /* 隠れている間に、フォーカスも外れている */
            }
            break;
        }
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
        volume_expose(e->xexpose.window);
        desktop_expose(e->xexpose.window);
        c = client_by_window(e->xexpose.window);
        if (c && c->frame == e->xexpose.window && !e->xexpose.count) frame_draw(c);
        break;
    case ButtonPress: on_button_press(&e->xbutton); break;
    case ButtonRelease:
        hold.until = 0;
        if (menu_active()) {
            if (e->xbutton.button > Button3) break;
            const MenuItem *it = menu_release(e->xbutton.button, e->xbutton.x_root, e->xbutton.y_root);
            if (!menu_active() && keys_menu_closed(it)) break;
            if (it) run_item(it);
            break;
        }
        drag_release(e->xbutton.button, e->xbutton.x_root, e->xbutton.y_root);
        break;
    case MotionNotify:
        /* 続けて届いた移動はまとめる。間に別のイベントがあれば、追い越さない */
        while (XEventsQueued(dpy, QueuedAfterReading)) {
            XEvent next;
            XPeekEvent(dpy, &next);
            if (next.type != MotionNotify) break;
            /* 途中で離れたことも見落とさない */
            hold_motion(e->xmotion.x_root, e->xmotion.y_root);
            drag_passed(e->xmotion.x_root, e->xmotion.y_root);
            menu_passed(e->xmotion.x_root, e->xmotion.y_root);
            XNextEvent(dpy, e);
            note_time(e);
        }
        hold_motion(e->xmotion.x_root, e->xmotion.y_root);
        if (menu_active()) menu_motion(e->xmotion.x_root, e->xmotion.y_root);
        else drag_pointer(e->xmotion.x_root, e->xmotion.y_root);
        break;
    case ClientMessage: ewmh_message(&e->xclient); break;
    case KeyPress: {
        if (!menu_active()) menu_client = None;  /* 前に開いた枠のメニューの対象を残さない */
        const MenuItem *it = keys_press(&e->xkey);
        if (it) run_item(it);
        break;
    }
    case KeyRelease: keys_release(&e->xkey); break;
    case MappingNotify:
        XRefreshKeyboardMapping(&e->xmapping);
        if (e->xmapping.request != MappingPointer) keys_grab();
        break;
    case SelectionRequest: on_selection_request(&e->xselectionrequest); break;
    case SelectionClear:
        if (xsettings_lost(e->xselectionclear.window)) break;
        if (e->xselectionclear.window == selection_owner) running = false, replaced = true;
        break;
    }
}

static void usage(FILE *f)
{
    fputs("使い方: s-x-window [-display 名前] [-scale 倍率] [-config ファイル] [-replace] [-version]\n"
          "        s-x-window [-display 名前] [-scale 倍率] -app 付属アプリの名前 [開くもの]\n", f);
}

int main(int argc, char **argv)
{
    const char *display = NULL;
    bool replace = false;
    const char *app = NULL, *app_arg = NULL;
    int want_scale = 0;
    const char *config = getenv("SXW_CONFIG");
    setlocale(LC_ALL, "");
#ifdef SXW_WAYLAND
    (void)app_arg;
#endif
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
        else if (!strcmp(a, "-config") && i + 1 < argc) {
            config = argv[++i];
            setenv("SXW_CONFIG", config, 1);
        } else if (!strcmp(a, "-app") && (i + 2 == argc || i + 3 == argc)) {  /* 付属アプリとして動く */
            app = argv[++i];
            if (i + 1 < argc) app_arg = argv[++i];
        } else if (!strcmp(a, "-about")) app = "about";  /* 0.1.0 が、入れ替わった新しい実行ファイルを起動するとき */
        else if (!strcmp(a, "-version")) return puts("s-x-window " VERSION), 0;
        else if (!strcmp(a, "-help")) return usage(stdout), 0;
        else return usage(stderr), 2;
    }
#ifdef SXW_WAYLAND
    if (app) return wayland_app(argv);
#endif
#ifdef SXW_WAYLAND
    const int scale_arg = want_scale;
#endif
    if (!(dpy = XOpenDisplay(display))) {
#ifdef SXW_WAYLAND
        fputs("s-x-window: Wayland の画面を始められない\n", stderr);
#else
        fputs("s-x-window: X サーバーに接続できない\n", stderr);
#endif
        return 1;
    }
#ifndef SXW_WAYLAND
    /* メニューから起動するアプリのため。Wayland のセッションの中で動いていても、こちらの画面に開かせる */
    setenv("DISPLAY", DisplayString(dpy), 1);
    setenv("GDK_BACKEND", "x11", 1);
    setenv("QT_QPA_PLATFORM", "xcb", 1);
    unsetenv("WAYLAND_DISPLAY");
#endif
    screen = DefaultScreen(dpy);
    root = DefaultRootWindow(dpy);
    XSetErrorHandler(on_error);
    intern_atoms();
#ifdef SXW_WAYLAND
reload:  /* 「再起動」。プロセスを替えるとアプリもすべて終わるので、設定を読み直すだけにする */
    config_reset();
#endif
    keys_defaults();
    config_load(config);
#ifndef SXW_WAYLAND
    if (!want_scale && app && getenv("SXW_SCALE")) want_scale = atoi(getenv("SXW_SCALE"));
#endif
    if (want_scale < 1 || want_scale > 8) want_scale = conf.scale;
#ifdef SXW_WAYLAND
    scale = wayland_scale(want_scale, conf.app_scale);
#else
    fit_scale = !want_scale;
    scale = want_scale ? want_scale : auto_scale();
#endif
    char self[4096];
    ssize_t len = readlink("/proc/self/exe", self, sizeof self - 1);
    if (len > 0) {
        self[len] = 0;
        char *gone = strstr(self, " (deleted)");  /* 入れ替えた新しい実行ファイルを使う */
        if (gone && !gone[10]) *gone = 0;
    } else snprintf(self, sizeof self, "%s", argv[0]);
#ifdef SXW_WAYLAND
    setenv("SXW_SELF", wayland_x_program(), 1);
#else
    setenv("SXW_SELF", self, 1);
#endif
#ifndef SXW_WAYLAND
    if (app) {
        read_monitors();  /* メニューの位置を決めるため */
        int r = app_main(app, app_arg);
        if (r < 0) fprintf(stderr, "s-x-window: %s という付属アプリはない\n", app);
        return r < 0 ? 2 : r;
    }
#endif
    fcntl(ConnectionNumber(dpy), F_SETFD, FD_CLOEXEC);
    char num[16];
    snprintf(num, sizeof num, "%d", scale);
    setenv("SXW_SCALE", num, 1);  /* 付属アプリが使う */

    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGINT);
    sigaddset(&set, SIGTERM);
    sigaddset(&set, SIGHUP);
    sigaddset(&set, SIGCHLD);
    sigaddset(&set, SESSION_SIGNAL);
    sigprocmask(SIG_BLOCK, &set, NULL);
    int sfd = signalfd(-1, &set, SFD_CLOEXEC | SFD_NONBLOCK);
    if (sfd < 0) {
        perror("s-x-window: signalfd");
        return 1;
    }

    const bool took_over = take_selection(replace);
    XSetErrorHandler(on_other_wm);
    XSelectInput(dpy, root, SubstructureRedirectMask | SubstructureNotifyMask | StructureNotifyMask |
                                PropertyChangeMask | FocusChangeMask);
    XSync(dpy, False);
    XSetErrorHandler(on_error);

    int rr_error;
    int shape_error;
    if (!XShapeQueryExtension(dpy, &shape_event, &shape_error)) shape_event = -1000;
    /* 主なモニターの切り替えなど、全体の大きさが変わらないものは RRNotify だけが届く */
    if (XRRQueryExtension(dpy, &rr_event, &rr_error))
        XRRSelectInput(dpy, root, RRScreenChangeNotifyMask | RRCrtcChangeNotifyMask | RROutputChangeNotifyMask);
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
    ewmh_init(selection_owner);
    keys_grab();
    xsettings_init();
    session_carry(false);
    manage_existing();
    if (!getenv("SXW_RESTARTED") && !took_over) session_restore();
    if (!getenv("SXW_RESTARTED")) {
        setenv(SESSION_FROM, "1", 1);
        for (int i = 0; i < conf.startup.n; i++) session_startup(spawn(conf.startup.item[i].cmd));
    }
    unsetenv(SESSION_FROM);
    unsetenv("SXW_RESTARTED");

    struct pollfd fds[3] = {{.fd = ConnectionNumber(dpy), .events = POLLIN}, {.fd = sfd, .events = POLLIN},
                            {.fd = -1, .events = POLLIN}};
    while (running) {
        /* イベントが途切れなくても終了のシグナルを見るように、ときどき抜ける */
        for (int n = 0; n < 100 && running && XPending(dpy); n++) {
            XEvent e;
            XNextEvent(dpy, &e);
            handle(&e);
        }
        if (!running) break;
        int t = menu_timeout(), h = hold_timeout(), v = volume_timeout(), s = session_timeout();
        if (t < 0 || (h >= 0 && h < t)) t = h;
        if (t < 0 || (v >= 0 && v < t)) t = v;
        if (t < 0 || (s >= 0 && s < t)) t = s;
        fds[2].fd = power_fd();  /* 負なら poll は見ない */
        if (poll(fds, 3, XPending(dpy) ? 0 : t) < 0 && errno != EINTR) break;
        power_tick();
        menu_tick();
        hold_tick();
        volume_tick();
        session_tick();
        struct signalfd_siginfo si;
        while (read(sfd, &si, sizeof si) == sizeof si) {
            if (si.ssi_signo == SIGCHLD) {
                pid_t pid;
                int status;
#ifdef SXW_WAYLAND
                while ((pid = wayland_reap(&status)) > 0) {
#else
                while ((pid = waitpid(-1, &status, WNOHANG)) > 0) {
#endif
                    volume_reaped(pid, status);
                    power_reaped(pid, status);
                    session_reaped(pid, status);
                }
            }
            else if ((int)si.ssi_signo == SESSION_SIGNAL) session_request((Window)(uint32_t)si.ssi_int);
            else running = false;
        }
    }
    if (!restarting && !replaced) session_exit();
    menu_close();
    drag_cancel();
    volume_tini();
    power_tini();
    /* 戻している途中でアプリが位置や親を変えると、その要求が失われるか、ウィンドウを奪い返してしまう */
    XEvent late;
    for (;;) {  /* 終わる直前にアプリが隠したものは、隠したことにする。管理をやめるときにグラブが解けるので、かけ直す */
        XGrabServer(dpy);
        XSync(dpy, False);
        /* 届いた順に扱う。大きさを変えた後で隠したものや、別の親へ移したものを取り違えないように。大きさを変えると、
           UnmapGravity のウィンドウが隠れることがあるので、なくなるまで繰り返す */
        if (!XCheckIfEvent(dpy, &late, is_change, NULL)) break;
        if (late.type == UnmapNotify) {
            handle(&late);
            continue;
        }
        Client *c = client_by_window(late.xconfigurerequest.window);
        if (!c || !client_moved_away(c)) client_configure_request(&late.xconfigurerequest);
    }
    client_release_all(restarting);
    desktop_tini();
    ewmh_tini(restarting);
    xsettings_tini();
    XUngrabKey(dpy, AnyKey, AnyModifier, root);
    XSelectInput(dpy, root, NoEventMask);
    XDestroyWindow(dpy, selection_owner);  /* 次のウィンドウマネージャは、これが消えるのを待っている */
    XSync(dpy, False);
    /* 終わる間に開こうとしたウィンドウ。ここで表示しておけば、次のウィンドウマネージャが見つける */
    trap_errors();
    while (XCheckTypedEvent(dpy, MapRequest, &late)) XMapWindow(dpy, late.xmaprequest.window);
    untrap_errors();
    XUngrabServer(dpy);
#ifdef SXW_WAYLAND
    if (restarting) {
        close(sfd);
        setenv("SXW_RESTARTED", "1", 1);
        session_carry(true);
        want_scale = scale_arg;
        restarting = false;
        running = true;
        goto reload;
    }
#endif
    XCloseDisplay(dpy);
    if (restarting) {
        sigdelset(&set, SESSION_SIGNAL);  /* 登録の要求は、止めたまま次に渡す。外すと、届いたときに終わってしまう */
        sigprocmask(SIG_UNBLOCK, &set, NULL);
        setenv("SXW_RESTARTED", "1", 1);
        session_carry(true);
        execvp(self, argv);
        execv("/proc/self/exe", argv);  /* 実行ファイルが消されていても、いま動いているものを使える */
        perror("s-x-window");
        return 1;
    }
    return 0;
}
