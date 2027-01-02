/* キーボードでの操作。どのアプリが入力を受け取っていても使えるように、root でキーをグラブする */
#define _GNU_SOURCE  /* asprintf */
#include "sxw.h"
#include <X11/XF86keysym.h>
#include <X11/keysym.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MODS (ShiftMask | ControlMask | Mod1Mask | Mod4Mask)

typedef enum {
    KEY_NONE, KEY_NEXT, KEY_PREV, KEY_CLOSE, KEY_MAXIMIZE, KEY_FULLSCREEN, KEY_MOVE, KEY_RESIZE, KEY_WINDOW_MENU,
    KEY_SYSTEM_MENU, KEY_APPS_MENU, KEY_DESKTOP_MENU, KEY_RAISE_LAST, KEY_LOWER_FIRST, KEY_EXEC,
    KEY_VOLUME_UP, KEY_VOLUME_DOWN, KEY_VOLUME_MUTE, KEY_SUSPEND,
    KEY_FILL, KEY_LEFT_HALF, KEY_RIGHT_HALF, KEY_RESTORE, KEY_ARRANGE, KEY_TILE, KEY_HIDE, KEY_SHOW_LAST,
    KEY_PREV_DESK, KEY_NEXT_DESK, KEY_MOVE_PREV_DESK, KEY_MOVE_NEXT_DESK,
} KeyAction;

static const char *const names[] = {
    "none", "next", "prev", "close", "maximize", "fullscreen", "move", "resize", "window-menu",
    "system-menu", "apps-menu", "desktop-menu", "raise-last", "lower-first", "exec",
    "volume-up", "volume-down", "volume-mute", "suspend",
    "fill", "left-half", "right-half", "restore", "arrange", "tile", "hide", "show-last",
    "prev-screen", "next-screen", "move-to-prev-screen", "move-to-next-screen",
};

typedef struct {
    unsigned int mods;
    KeySym sym;
    KeyAction act;
    char *cmd;
} Bind;

static Bind *bind;
static int nbind;
static unsigned int numlock;

static const struct { const char *name; unsigned int mask; } mod_names[] = {
    {"Shift", ShiftMask}, {"Ctrl", ControlMask}, {"Control", ControlMask}, {"Alt", Mod1Mask}, {"Super", Mod4Mask},
};

/* key に action を割り当てる。同じキーの前の割り当ては置き換える。書き方が違えば、その理由を返す */
const char *keys_bind(const char *key, const char *action, const char *cmd)
{
    unsigned int mods = 0;
    for (const char *plus; (plus = strchr(key, '+')) && plus[1]; key = plus + 1) {
        size_t i = 0, n = sizeof mod_names / sizeof *mod_names;
        while (i < n && (strlen(mod_names[i].name) != (size_t)(plus - key) ||
                         strncmp(mod_names[i].name, key, plus - key)))
            i++;
        if (i == n) return "Shift、Ctrl、Alt、Super のどれでもない";
        mods |= mod_names[i].mask;
    }
    KeySym sym = XStringToKeysym(key), lower, upper;
    if (sym == NoSymbol) {  /* Space のように、X の名前と大文字・小文字だけが違うもの */
        char low[32];
        size_t n = strlen(key);
        for (size_t i = 0; i <= n && n < sizeof low; i++) low[i] = key[i] >= 'A' && key[i] <= 'Z' ? key[i] + 32 : key[i];
        if (n < sizeof low) sym = XStringToKeysym(low);
    }
    if (sym == NoSymbol) return "キーの名前が違う";
    XConvertCase(sym, &lower, &upper);
    sym = lower;
    size_t act = 0;
    while (act < sizeof names / sizeof *names && strcmp(names[act], action)) act++;
    if (act == sizeof names / sizeof *names) return "操作の名前が違う";
    if (act == KEY_EXEC && !*cmd) return "コマンドが要る";
    int i = 0;
    while (i < nbind && (bind[i].mods != mods || bind[i].sym != sym)) i++;
    if (i < nbind) {
        free(bind[i].cmd);
        memmove(bind + i, bind + i + 1, (--nbind - i) * sizeof *bind);
    }
    Bind *p = realloc(bind, (nbind + 1) * sizeof *p);
    if (!p) return "メモリが足りない";
    bind = p;
    bind[nbind++] = (Bind){mods, sym, act, act == KEY_EXEC ? strdup(cmd) : NULL};
    return NULL;
}

#ifdef SXW_WAYLAND
void keys_reset(void)
{
    while (nbind) free(bind[--nbind].cmd);
}
#endif

void keys_defaults(void)
{
    static const char *const def[][2] = {
        {"Alt+Tab", "next"}, {"Alt+Shift+Tab", "prev"}, {"Alt+F4", "close"}, {"Alt+F7", "move"}, {"Alt+F8", "resize"},
        {"Alt+F10", "maximize"}, {"Alt+F11", "fullscreen"}, {"Alt+space", "window-menu"}, {"Alt+F1", "apps-menu"},
        {"Alt+F2", "system-menu"}, {"Alt+F3", "desktop-menu"},
        {"XF86AudioRaiseVolume", "volume-up"}, {"XF86AudioLowerVolume", "volume-down"}, {"XF86AudioMute", "volume-mute"},
        {"XF86PowerOff", "suspend"},
        {"Super+Up", "fill"}, {"Super+Left", "left-half"}, {"Super+Right", "right-half"}, {"Super+Down", "restore"},
        {"Super+h", "hide"}, {"Super+Shift+h", "show-last"},
        {"Ctrl+Alt+Left", "prev-screen"}, {"Ctrl+Alt+Right", "next-screen"},
        {"Ctrl+Alt+Shift+Left", "move-to-prev-screen"}, {"Ctrl+Alt+Shift+Right", "move-to-next-screen"},
    };
    for (size_t i = 0; i < sizeof def / sizeof *def; i++) keys_bind(def[i][0], def[i][1], "");
}

static bool power_taken[256];  /* 電源ボタンの修飾キーの組み合わせのうち、ほかのプログラムがグラブしているもの */
static bool power_grabbed;  /* 修飾なしの XF86PowerOff に操作を割り当て、グラブできた */

bool keys_handles_power(void)
{
    return power_grabbed;
}

/* キーの割り当て。Tab と ISO_Left_Tab のように、名前が違っても同じキーなら、後で割り当てたほうを使う */
static int lookup(unsigned int mods, KeyCode k)
{
    int i = nbind - 1;
    while (i >= 0 && (bind[i].mods != mods || XKeysymToKeycode(dpy, bind[i].sym) != k)) i--;
    return i;
}

/* 割り当てたキーをグラブする。キー配列が変わったときにも呼ぶ */
void keys_grab(void)
{
    numlock = 0;
    XModifierKeymap *m = XGetModifierMapping(dpy);
    KeyCode nl = XKeysymToKeycode(dpy, XK_Num_Lock);
    for (int i = 0; m && nl && i < 8 * m->max_keypermod; i++)
        if (m->modifiermap[i] == nl) numlock = 1u << (i / m->max_keypermod);
    if (m) XFreeModifiermap(m);
    XUngrabKey(dpy, AnyKey, AnyModifier, root);
    KeyCode pk = XKeysymToKeycode(dpy, XF86XK_PowerOff);
    for (int i = 0; i < nbind; i++) {
        KeyCode k = XKeysymToKeycode(dpy, bind[i].sym);
        if (!k || k == pk || bind[i].act == KEY_NONE || lookup(bind[i].mods, k) != i) continue;
        trap_errors();
        /* NumLock と CapsLock がどの状態でも届くようにする */
        XGrabKey(dpy, k, bind[i].mods, root, False, GrabModeAsync, GrabModeAsync);
        XGrabKey(dpy, k, bind[i].mods | LockMask, root, False, GrabModeAsync, GrabModeAsync);
        if (numlock) {
            XGrabKey(dpy, k, bind[i].mods | numlock, root, False, GrabModeAsync, GrabModeAsync);
            XGrabKey(dpy, k, bind[i].mods | numlock | LockMask, root, False, GrabModeAsync, GrabModeAsync);
        }
        untrap_errors();  /* ほかのプログラムが使っているキーは、そちらに譲る */
    }
    /* 電源ボタンは、修飾キー (NumLock、CapsLock、AltGr なども) を押したままでも受け取る。logind の処理を
       止めているので、届かないと何も起きない。AnyModifier は 1 つでも競合すると全体が失敗するので、
       組み合わせごとにグラブし、ほかのプログラムがグラブしている組み合わせだけを譲る。
       修飾付きの割り当てがない組み合わせは、修飾なしの割り当てを使う。none の組み合わせはグラブしない */
    power_grabbed = false;
    memset(power_taken, 0, sizeof power_taken);
    int plain = pk ? lookup(0, pk) : -1;
    /* 修飾なしが none なら、logind の処理を止めない。logind は修飾キーを見ずに処理するので、修飾付きの割り当ても
       使わず、ほかのプログラムがグラブできるようにする */
    const bool leave = plain < 0 || bind[plain].act == KEY_NONE;
    for (unsigned int m = 0; pk && m < 256 && !(leave && power_systemd()); m++) {
        int i = lookup(m & MODS, pk);
        if (i < 0) i = plain;
        if (i < 0 || bind[i].act == KEY_NONE) continue;
        trap_errors();
        XGrabKey(dpy, pk, m, root, False, GrabModeAsync, GrabModeAsync);
        bool failed = untrap_errors();
        power_taken[m] = failed;  /* ほかのプログラムに譲った */
        if (!m && !failed) power_grabbed = true;
        /* 修飾なしを譲ったら、logind があれば電源ボタンはそちらとほかのプログラムに任せるので、ほかもグラブしない */
        if (!m && failed && power_systemd()) break;  /* 修飾なしを受け取れれば、logind の処理を止める */
    }
    power_update();  /* 電源ボタンを受け取れるときだけ、logind の処理を止める */
}

static const Bind *find(const XKeyEvent *e)
{
    int i = lookup(e->state & MODS, e->keycode);
    return i < 0 || bind[i].act == KEY_NONE ? NULL : &bind[i];
}

static KeyCode released;         /* 最後に離したキーと、その時刻 */
static Time released_at;
static Menu windows;             /* 切り替えるウィンドウの一覧 */
static bool switching;
static unsigned int switch_mods; /* 離したら決まる修飾キー */

/* スリープする前に、切り替えの途中なら取りやめる */
void keys_end_switch(void)
{
    switching = false;
}

static void run_switch(const MenuItem *it)
{
    switching = false;
    Client *c = it ? client_by_window(it->win) : NULL;
    if (c) client_raise(c);
}

static Bool is_key(Display *d, XEvent *e, XPointer found)
{
    (void)d;
    if (e->type == KeyPress || e->type == KeyRelease) *(bool *)found = true;
    return False;
}

/* 一覧を開くまでの間に修飾キーが離されると、その KeyRelease は届かない。届いたキーをすべて処理した後で、
   もう押されていなければ、選ばれているウィンドウに決める */
static void settle_switch(void)
{
    if (!switching || !menu_active()) return;
    Window r, w;
    int x, y, wx, wy;
    unsigned int mask = 0;
    XQueryPointer(dpy, root, &r, &w, &x, &y, &wx, &wy, &mask);
    XEvent e;
    bool more = false;
    XCheckIfEvent(dpy, &e, is_key, (XPointer)&more);
    if (!more && !(mask & switch_mods)) run_switch(menu_key(XK_Return));
}

static void start_switch(const Bind *b)
{
    menu_clear(&windows);
    int at = -1, n = 0;
    client_rank_all();
    for (int l = LAYER_NOTIFY; l >= LAYER_DESKTOP; l--)  /* 見えている重なり順に並べる */
        for (Client *c = clients; c; c = c->next) {
            if (c->unmanaged_type || !client_shown(c) || c->rank != l || client_blocked(c)) continue;  /* 遮られたものを選んでも切り替わらない */
            if (c == active) at = n;
            n++;
            menu_add(&windows, c->title && *c->title ? c->title : "(名前なし)", ACT_WINDOW, NULL);
            if (windows.n == n) windows.item[n - 1].win = c->win;
        }
    for (Client *c = NULL; (c = client_hidden_after(c ? c->hidden : 0));) {  /* 隠したものは、最後に並べる。モーダルに遮られていても、選ぶと一緒に出る */
        char *label;
        if (asprintf(&label, "(隠) %s", c->title && *c->title ? c->title : "(名前なし)") < 0) return;
        n++;
        menu_add(&windows, label, ACT_WINDOW, NULL);
        free(label);
        if (windows.n == n) windows.item[n - 1].win = c->win;
    }
    if (!n || windows.n != n) return;
    int sel = b->act == KEY_NEXT ? (at + 1) % n : at < 1 ? n - 1 : at - 1;
    if (!menu_open_keys(&windows, true, sel)) return;
    switching = true;
    switch_mods = b->mods & ~ShiftMask;
    settle_switch();
}

/* メニューがポインターの操作で閉じた。ウィンドウの一覧だったら、選ばれたものを前に出して真を返す */
bool keys_menu_closed(const MenuItem *it)
{
    if (!switching) return false;
    run_switch(it);
    return true;
}

/* 切り替えの途中でウィンドウが消えたら、やめる */
void keys_client_gone(const Client *c)
{
    if (!switching || c->unmanaged_type) return;  /* 通知などは一覧に載せていない */
    switching = false;
    menu_close();
}

/* 項目が選ばれたら返す */
const MenuItem *keys_press(XKeyEvent *e)
{
    KeySym k = XLookupKeysym(e, 0);
    /* ほかのプログラムに譲った組み合わせは、メニューなどでキーボードをグラブしていて届いても処理しない */
    if (k == XF86XK_PowerOff && power_taken[e->state & 0xff]) return NULL;
    const Bind *b = find(e);
    /* ウィンドウの切り替え中など、修飾キーを押したままでも、電源ボタンには修飾なしの割り当てを使う */
    if (!b && k == XF86XK_PowerOff && lookup(e->state & MODS, e->keycode) < 0) {  /* none を割り当てた組み合わせは除く */
        int i = lookup(0, e->keycode);
        if (i >= 0 && bind[i].act != KEY_NONE) b = &bind[i];
    }
    /* logind の処理を止められていない間の電源ボタンは、logind に任せる。何を割り当てていても重ねて処理しない */
    bool power = b && b->sym == XF86XK_PowerOff;  /* 修飾付きの割り当てでも、電源ボタンなら logind と重なる */
    if (power && power_defers(e->time)) return NULL;
    /* 復帰させた押下は、何を割り当てていても捨てる */
    if (power && !(e->keycode == released && e->time == released_at) && power_wake_press()) return NULL;
    /* 電源ボタンに割り当てた操作は、メニューやドラッグの途中でもする。logind には処理させていないので、
       捨てると何も起きない。メニュー、ドラッグ、切り替えはやめる */
    const bool repeat = e->keycode == released && e->time == released_at;  /* 押し続けると、離したのと同じ時刻にまた押したことになる */
    if (power && b->act != KEY_SUSPEND && !repeat && (menu_active() || drag_active())) {
        keys_end_switch();
        menu_close();
        drag_cancel();
        hold_cancel();
    }
    /* 音量は、メニューやドラッグの途中でも変える。押し続けたときも繰り返して変える */
    if (b && (b->act == KEY_VOLUME_UP || b->act == KEY_VOLUME_DOWN || b->act == KEY_VOLUME_MUTE)) {
        if (b->act == KEY_VOLUME_MUTE && e->keycode == released && e->time == released_at) return NULL;
        volume_change(b->act == KEY_VOLUME_UP ? 1 : b->act == KEY_VOLUME_DOWN ? -1 : 0);
        return NULL;
    }
    /* 電源ボタンも、メニューやドラッグの途中で受け付ける。logind には処理させていない */
    if (b && b->act == KEY_SUSPEND) {
        if (!(e->keycode == released && e->time == released_at)) power_suspend();
        return NULL;
    }
    if (repeat && (menu_active() || drag_active()) &&
        (k == XK_space || k == XK_Return || k == XK_KP_Enter || k == XK_Escape))
        return NULL;  /* メニューを開いたキーを離す前に、項目を決めてしまわないようにする */
    if (menu_active()) {
        if (switching && b && (b->act == KEY_NEXT || b->act == KEY_PREV)) k = b->act == KEY_NEXT ? XK_Down : XK_Up;
        else if (k == XK_Tab) k = e->state & ShiftMask ? XK_Up : XK_Down;
        const MenuItem *it = menu_key(k);
        if (!switching) return it;
        if (!menu_active()) run_switch(it);
        settle_switch();
        return NULL;
    }
    if (drag_active()) {
        if (!drag_key(k, e->state) && k == XK_Escape) drag_cancel();
        return NULL;
    }
    if (!b) return NULL;
    if (repeat) return NULL;  /* 閉じる操作やコマンドの実行を繰り返さない */
    switch (b->act) {
    case KEY_NEXT: case KEY_PREV: start_switch(b); return NULL;
    case KEY_SYSTEM_MENU: desktop_menu_keys(0); return NULL;
    case KEY_APPS_MENU: desktop_menu_keys(1); return NULL;
    case KEY_DESKTOP_MENU: desktop_menu_keys(2); return NULL;
    case KEY_RAISE_LAST: client_raise_last(); return NULL;
    case KEY_LOWER_FIRST: client_lower_first(); return NULL;
    case KEY_ARRANGE: client_arrange(); return NULL;
    case KEY_TILE: client_tile(); return NULL;
    case KEY_SHOW_LAST: client_show_last(); return NULL;
    case KEY_PREV_DESK: client_go_desk((desk_now + DESKS - 1) % DESKS, false); return NULL;
    case KEY_NEXT_DESK: client_go_desk((desk_now + 1) % DESKS, false); return NULL;
    case KEY_MOVE_PREV_DESK: client_go_desk((desk_now + DESKS - 1) % DESKS, true); return NULL;
    case KEY_MOVE_NEXT_DESK: client_go_desk((desk_now + 1) % DESKS, true); return NULL;
    case KEY_EXEC:
        session_goes_on();
        spawn(b->cmd);
        return NULL;
    default: break;
    }
    if (!active) return NULL;
    if (client_blocked(active)) {
        client_raise(active);
        return NULL;
    }
    switch (b->act) {
    case KEY_CLOSE: client_close(active, last_time); break;
    case KEY_MAXIMIZE: client_set_maximized(active, active->maximized == FILL_ALL ? FILL_NONE : FILL_ALL); break;
    case KEY_HIDE: client_hide(active); break;
    case KEY_FILL: client_fill(active, FILL_ALL, NULL); break;
    case KEY_LEFT_HALF: client_fill(active, FILL_LEFT, NULL); break;
    case KEY_RIGHT_HALF: client_fill(active, FILL_RIGHT, NULL); break;
    case KEY_RESTORE: client_fill(active, FILL_NONE, NULL); break;
    case KEY_FULLSCREEN: client_set_fullscreen(active, !active->fullscreen); break;
    case KEY_MOVE: drag_start_keys(active, false); break;
    case KEY_RESIZE: drag_start_keys(active, true); break;
    case KEY_WINDOW_MENU: window_menu(active, 0, 0, true); break;
    default: break;
    }
    return NULL;
}

void keys_release(XKeyEvent *e)
{
    released = e->keycode;
    released_at = e->time;
    if (!switching || !menu_active()) return;
    KeySym k = XLookupKeysym(e, 0);
    unsigned int m = k == XK_Alt_L || k == XK_Alt_R || k == XK_Meta_L || k == XK_Meta_R ? Mod1Mask
                     : k == XK_Control_L || k == XK_Control_R                          ? ControlMask
                     : k == XK_Super_L || k == XK_Super_R                              ? Mod4Mask
                                                                                       : 0;
    if (m & switch_mods && !(e->state & switch_mods & ~m)) run_switch(menu_key(XK_Return));
    else settle_switch();
}
