/* 背景、左端のアイコン、メニューの中身。絵柄はすべて s-x-window で描いたもの */
#include "sxw.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <signal.h>
#include <unistd.h>

#define CELL_W 45
#define CELL_H 31
#define ICONS 4  /* 左端の上に並べるアイコンの数 */

Window launcher, shortcut[SHORTCUTS], tray;
static int tray_n;       /* 並べているアイコンの数 */
static bool tray_more;   /* 並べきれないので、一番下を、残りの一覧を開くボタンにしてある */
static const char *const shortcut_app[SHORTCUTS] = {"files", "trash"};
static Menu menu_logo, menu_machine, menu_desktop, menu_window, menu_quit, menu_tray;

/* 幅 2 ドットの線を引く */
static void line(Canvas *v, int x0, int y0, int x1, int y1, enum color c)
{
    int n = abs(x1 - x0) > abs(y1 - y0) ? abs(x1 - x0) : abs(y1 - y0);
    for (int i = 0; i <= n; i++) {
        int x = x0 + (n ? (x1 - x0) * i / n : 0), y = y0 + (n ? (y1 - y0) * i / n : 0);
        fill(v, x, y, x + 1, y + 1, c);
    }
}

static void draw_logo(Canvas *v, int y)
{
    static const int8_t s[][4] = {
        {18, 6, 10, 6}, {10, 6, 7, 13}, {7, 13, 15, 13}, {15, 13, 12, 21}, {12, 21, 4, 21},  /* S */
        {18, 13, 22, 13},                                                                    /* - */
        {26, 6, 34, 21}, {39, 6, 24, 21},                                                    /* X */
    };
    for (int pass = 1; pass >= 0; pass--)
        for (size_t i = 0; i < sizeof s / sizeof *s; i++)
            line(v, s[i][0] + pass, y + s[i][1] + pass, s[i][2] + pass, y + s[i][3] + pass, pass ? K : G);
}

static void raised(Canvas *v, int x0, int y0, int x1, int y1)
{
    fill(v, x0, y0, x1, y1, K);
    fill(v, x0, y0, x1 - 1, y1 - 1, W);
    fill(v, x0 + 1, y0 + 1, x1 - 1, y1 - 1, L);
}

static void draw_machine(Canvas *v, int y)
{
    raised(v, 5, y + 4, 26, y + 19);
    fill(v, 8, y + 7, 23, y + 16, K);
    line(v, 10, y + 9, 13, y + 9, D);
    raised(v, 29, y + 3, 33, y + 24);  /* 左右に分かれた本体 */
    raised(v, 35, y + 3, 39, y + 24);
    for (int i = 0; i < 4; i++) fill(v, 36, y + 13 + 2 * i, 37, y + 13 + 2 * i, D);
    fill(v, 30, y + 6, 31, y + 7, G);
    raised(v, 4, y + 21, 26, y + 26);
    for (int i = 0; i < 9; i++) fill(v, 6 + 2 * i, y + 23, 6 + 2 * i, y + 23, K);
    fill(v, 9, y + 25 - 1, 19, y + 24, D);
}

/* 重なった 2 枚のウィンドウと、前 (up) か後ろへ動く向きの矢印 */
static void draw_order(Canvas *v, int x, int y, bool up)
{
    raised(v, x + 2, y + 4, x + 12, y + 13);
    raised(v, x + 6, y + 9, x + 17, y + 19);
    fill(v, x + 7, y + 10, x + 15, y + 11, up ? D : W);
    fill(v, x + 3, y + 5, x + 10, y + 6, up ? W : D);
    for (int i = 0; i < 4; i++) {
        int a = up ? y + 21 + i : y + 26 - i;
        fill(v, x + 9 - i, a, x + 9 + i, a, K);
    }
    fill(v, x + 8, up ? y + 25 : y + 21, x + 10, up ? y + 26 : y + 22, K);
}

/* 幅 w の枠のタイトルバーが、左端のアイコンの後ろに隠れて、つかめなくならないようにする */
void desktop_clear_launcher(int w, int *x, int y)
{
    Rect m = monitor_at(0, 0);
    int keep = 16 * scale, right = m.x + CELL_W * scale;
    if (y >= m.y + (ICONS + tray_n) * CELL_H * scale || y + keep <= m.y) return;
    if (*x + w < right + keep) *x = right + keep - w;
}

static unsigned int used_desks;  /* ウィンドウのある画面。1 << 番号 の和 */

/* 4 枚の画面を 2×2 に並べ、いまの画面を W、ほかを L で塗る。ウィンドウのある画面には、小さな枠を描く */
static void draw_desks(Canvas *v, int y)
{
    for (int i = 0; i < DESKS; i++) {
        const int x = 3 + 20 * (i % 2), t = y + 3 + 13 * (i / 2);
        fill(v, x, t, x + 17, t + 10, K);
        fill(v, x + 1, t + 1, x + 16, t + 9, i == desk_now ? W : D);
        if (!(used_desks >> i & 1)) continue;
        fill(v, x + 4, t + 3, x + 12, t + 7, K);
        fill(v, x + 5, t + 5, x + 11, t + 6, L);
    }
}

static void launcher_draw(void)
{
    Canvas v = canvas_new(CELL_W, ICONS * CELL_H, K);
    for (int i = 0; i < ICONS; i++) {
        int y = i * CELL_H;
        fill(&v, 0, y, 43, y, W);
        fill(&v, 0, y, 0, y + 28, W);
        fill(&v, 1, y + 1, 43, y + 28, D);
        dot(&v, 0, y + 30, D);
    }
    draw_logo(&v, 0);
    draw_machine(&v, CELL_H);
    int y = 2 * CELL_H;
    fill(&v, 21, y, 21, y + 28, K);
    fill(&v, 22, y, 22, y + 28, W);
    draw_order(&v, 1, y, true);
    draw_order(&v, 23, y, false);
    draw_desks(&v, 3 * CELL_H);
    blit(&v, launcher, 0, 0, 0);
    canvas_free(&v);
}

/* 上から i 番目のアイコンのウィンドウ */
static Client *tray_client(int i)
{
    Client *c = client_hidden_after(0);
    while (c && i-- > 0) c = client_hidden_after(c->hidden);
    return c;
}

/* タイトルを 2 行に分けて書く */
static void tray_draw(void)
{
    if (!tray_n) return;
    Canvas v = canvas_new(CELL_W, tray_n * CELL_H, K);
    Client *c = client_hidden_after(0);
    for (int i = 0; i < tray_n; i++, c = c ? client_hidden_after(c->hidden) : NULL) {
        const int y = i * CELL_H;
        fill(&v, 0, y, CELL_W - 2, y + CELL_H - 2, W);
        fill(&v, 1, y + 1, CELL_W - 2, y + CELL_H - 2, L);
        if (tray_more && i == tray_n - 1) {
            for (int k = 0; k < 3; k++) fill(&v, 13 + 8 * k, y + 14, 15 + 8 * k, y + 16, K);
            break;
        }
        const char *s = c && c->title && *c->title ? c->title : "(名前なし)";
        for (int row = 0; row < 2 && *s; row++) {
            char part[64];
            size_t n = 0;
            for (int w = 0; *s;) {
                const char *next = s;
                w += text_next(&next);
                if (w > CELL_W - 3 || n + (next - s) >= sizeof part) break;
                memcpy(part + n, s, next - s);
                n += next - s;
                s = next;
            }
            part[n] = 0;
            text(&v, 2, y + 3 + 12 * row, CELL_W - 3, part, K);
        }
    }
    blit(&v, tray, 0, 0, 0);
    canvas_free(&v);
}

void desktop_tray(void)
{
    if (!tray) return;
    static int drawn = -1;
    unsigned int used = 0;
    for (const Client *c = clients; c; c = c->next)
        if (!c->hidden && c->desk >= 0) used |= 1u << c->desk;
    if (used != used_desks || drawn != desk_now) {
        used_desks = used;
        drawn = desk_now;
        launcher_draw();
    }
    const Rect m = monitor_at(0, 0);
    int n = 0;
    for (const Client *c = NULL; (c = client_hidden_after(c ? c->hidden : 0));) n++;
    int room = (m.h / scale - ICONS * CELL_H - SHORTCUTS * (CELL_H + 14)) / CELL_H;  /* 下のアイコンには重ねない */
    if (room < 1) room = 1;
    tray_more = n > room;
    if (tray_more) n = room;
    tray_n = n;
    if (!n) {
        XUnmapWindow(dpy, tray);
        return;
    }
    XMoveResizeWindow(dpy, tray, m.x, m.y + ICONS * CELL_H * scale, CELL_W * scale, n * CELL_H * scale);
    XMapWindow(dpy, tray);
    tray_draw();
}

static void tray_press(const XButtonEvent *e)
{
    const int i = e->y / (CELL_H * scale);
    if (i >= tray_n || (e->button != Button1 && e->button != Button3)) return;
    Client *c = tray_client(i);
    if (!c) return;
    if (tray_more && i == tray_n - 1) {
        menu_clear(&menu_tray);
        for (; c; c = client_hidden_after(c->hidden)) {
            const int n = menu_tray.n;
            menu_add(&menu_tray, c->title && *c->title ? c->title : "(名前なし)", ACT_WINDOW, NULL);
            if (menu_tray.n > n) menu_tray.item[n].win = c->win;
        }
        menu_open(&menu_tray, e->x_root, e->y_root);
        if (e->button == Button1) menu_hold();  /* 左ボタンを離すのを待つ */
    } else if (e->button == Button1) {
        client_raise(c);
    } else {
        window_menu(c, e->x_root, e->y_root, false);
    }
}

static void draw_background(void)
{
    /* 16×16 ドットのうち 80 個 (31%) を L にした網目 */
    static const uint16_t row[4] = {0x1111, 0x8a8a, 0x4444, 0xa2a2};
    Canvas v = canvas_new(16, 16, D);
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 16; x++)
            if (row[y % 4] >> x & 1) dot(&v, x, y, L);
    Pixmap p = XCreatePixmap(dpy, root, 16 * scale, 16 * scale, DefaultDepth(dpy, screen));
    blit(&v, p, 0, 0, 0);
    XSetWindowBackgroundPixmap(dpy, root, p);
    XClearWindow(dpy, root);
    XFreePixmap(dpy, p);
    canvas_free(&v);
}

static bool runnable(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode) && access(path, X_OK) == 0;
}

/* コマンドの先頭の語が PATH にあるか。前に付いた「変数=値」は読み飛ばす */
static bool found(const char *cmd)
{
    for (size_t l; (l = strcspn(cmd, " ")) && memchr(cmd, '=', l);) {
        cmd += l;
        cmd += strspn(cmd, " ");
    }
    char name[256], path[4096];
    size_t n = strcspn(cmd, " ");
    if (!n || n >= sizeof name) return false;
    memcpy(name, cmd, n);
    name[n] = 0;
    if (strchr(name, '/')) return runnable(name);
    const char *p = getenv("PATH");
    while (p && *p) {
        size_t l = strcspn(p, ":");
        if ((size_t)snprintf(path, sizeof path, "%.*s/%s", (int)l, p, name) < sizeof path && runnable(path))
            return true;
        p += l + (p[l] == ':');
    }
    return false;
}

/* 候補のうち最初に見つかったコマンドを項目にする。どれもなければ選べない項目にする */
static void add_app(const char *label, const char *const *cmds)
{
    for (; *cmds; cmds++)
        if (found(*cmds)) {
            menu_add(&menu_machine, label, ACT_EXEC, *cmds);
            return;
        }
    menu_add(&menu_machine, label, ACT_DISABLED, NULL);
}

/* 付属アプリを項目にする */
static void add_own(Menu *m, const char *label, const char *name)
{
    char cmd[96];
    snprintf(cmd, sizeof cmd, "exec \"$SXW_SELF\" -scale %d -app %s", scale, name);
    menu_add(m, label, ACT_EXEC, cmd);
}

#define CMDS(...) (const char *const[]){__VA_ARGS__, NULL}

static void add_default_apps(void)
{
#ifdef SXW_WAYLAND
    add_app("端末", CMDS("foot", "x-terminal-emulator"));
#endif
    add_own(&menu_machine, "文書編集", "edit");
    add_own(&menu_machine, "コンソール", "console");
    add_own(&menu_machine, "文字選択", "chars");
    add_own(&menu_machine, "電卓", "calc");
    add_own(&menu_machine, "時計", "clock");
    add_own(&menu_machine, "コントロールパネル", "panel");
    add_own(&menu_machine, "アイコンメンテ", "iconmnt");
    add_app("ブラウザ", CMDS("x-www-browser", "firefox", "chromium", "google-chrome"));  /* SX-Window にはない */
}

static void add_config(Menu *m, const Menu *from)
{
    for (int i = 0; i < from->n; i++) menu_add(m, from->item[i].label, from->item[i].act, from->item[i].cmd);
}

static void build_menus(void)
{
    menu_add(&menu_logo, "シェル情報", ACT_ABOUT, NULL);
    add_own(&menu_logo, "メモリ情報", "meminfo");
    add_own(&menu_logo, "ドライブトレイ", "drives");
    add_own(&menu_logo, "画面状態の記憶", "screenstate");
    add_own(&menu_logo, "クリップボード", "clipboard");
    menu_add(&menu_logo, "全クローズ", ACT_CLOSE_ALL, NULL);
    menu_add(&menu_logo, "", ACT_SEPARATOR, NULL);
    menu_add(&menu_logo, "再起動", ACT_RESTART, NULL);
    menu_add(&menu_logo, "終了", ACT_QUIT, NULL);

    if (power_can_suspend()) menu_add(&menu_quit, "スリープ", ACT_SUSPEND, NULL);
    menu_add(&menu_quit, "ログアウト", ACT_LOGOUT, NULL);
    menu_add(&menu_quit, "パソコンを再起動", ACT_END, "exec systemctl reboot");
    menu_add(&menu_quit, "電源を切る", ACT_END, "exec systemctl poweroff");

    if (conf.apps.n) add_config(&menu_machine, &conf.apps);  /* 設定ファイルに項目があれば、それだけを並べる */
    else add_default_apps();

    menu_add(&menu_desktop, "デスクトップの整頓", ACT_ARRANGE, NULL);
    menu_add(&menu_desktop, "並べて表示", ACT_TILE, NULL);
    add_own(&menu_desktop, "スタート画面設定", "startscreen");
    add_config(&menu_desktop, &conf.desktop);
}

void desktop_init(void)
{
    build_menus();
    draw_background();
    /* 背景の右クリックを受け取る。ほかのプログラムがすでに受け取っていれば、背景のメニューは出さない */
    XWindowAttributes ra;
    XGetWindowAttributes(dpy, root, &ra);
    trap_errors();
    XSelectInput(dpy, root, ra.your_event_mask | ButtonPressMask | ButtonReleaseMask | Button1MotionMask);
    if (untrap_errors()) fputs("s-x-window: ほかのプログラムが背景のクリックを受け取っている\n", stderr);
    XSetWindowAttributes a = {.override_redirect = True, .background_pixmap = None, .cursor = cursor_arrow,
                              .event_mask = ExposureMask | ButtonPressMask | ButtonReleaseMask | Button1MotionMask};
    Rect m = monitor_at(0, 0);
    launcher = XCreateWindow(dpy, root, m.x, m.y, CELL_W * scale, ICONS * CELL_H * scale, 0, CopyFromParent, InputOutput,
                             CopyFromParent, CWOverrideRedirect | CWBackPixmap | CWEventMask | CWCursor, &a);
    XMapRaised(dpy, launcher);
    for (int i = 0; i < SHORTCUTS; i++)
        shortcut[i] = XCreateWindow(dpy, root, m.x, m.y, CELL_W * scale, CELL_H * scale, 0, CopyFromParent, InputOutput,
                                    CopyFromParent, CWOverrideRedirect | CWBackPixmap | CWEventMask | CWCursor, &a);
    tray = XCreateWindow(dpy, root, m.x, m.y, CELL_W * scale, CELL_H * scale, 0, CopyFromParent, InputOutput,
                         CopyFromParent, CWOverrideRedirect | CWBackPixmap | CWEventMask | CWCursor, &a);
    desktop_place();
}

/* モニターの構成が変わったとき、左端のアイコンを見える位置に移す */
void desktop_place(void)
{
    Rect m = monitor_at(0, 0);
    XMoveWindow(dpy, launcher, m.x, m.y);
    desktop_tray();
    for (int i = 0; i < SHORTCUTS; i++) {
        int y = m.h - (SHORTCUTS - i) * (CELL_H + 14) * scale;
        XMoveWindow(dpy, shortcut[i], m.x, m.y + y);
        if (y < ICONS * CELL_H * scale) XUnmapWindow(dpy, shortcut[i]);  /* 上のアイコンと重なる */
        else {
            XLowerWindow(dpy, shortcut[i]);
            XMapWindow(dpy, shortcut[i]);
        }
    }
}

bool desktop_owns(Window w)
{
    for (int i = 0; i < SHORTCUTS; i++)
        if (w == shortcut[i]) return true;
    return w == launcher || w == tray;
}

static void shortcut_draw(int i)
{
    Canvas v = canvas_new(CELL_W, CELL_H, K);
    fill(&v, 0, 0, CELL_W - 2, CELL_H - 2, W);
    fill(&v, 1, 1, CELL_W - 2, CELL_H - 2, D);
    if (i == 0) draw_home(&v, 0, 0);
    else draw_cleaner(&v, 0, -1);
    blit(&v, shortcut[i], 0, 0, 0);
    canvas_free(&v);
}

void desktop_expose(Window w)
{
    if (w == launcher) launcher_draw();
    if (w == tray) tray_draw();
    for (int i = 0; i < SHORTCUTS; i++)
        if (w == shortcut[i]) shortcut_draw(i);
}

/* 続けて 2 回押したら開く */
static void shortcut_press(int i, const XButtonEvent *e)
{
    static int last = -1;
    static Time at;
    if (e->button != Button1) return;
    if (i == last && (uint32_t)(e->time - at) < 500) {
        char cmd[96];
        snprintf(cmd, sizeof cmd, "exec \"$SXW_SELF\" -scale %d -app %s", scale, shortcut_app[i]);
        spawn(cmd);
        i = -1;
    }
    last = i;
    at = e->time;
}

void desktop_tini(void)
{
    XDestroyWindow(dpy, launcher);
    XDestroyWindow(dpy, tray);
    menu_clear(&menu_tray);
    for (int i = 0; i < SHORTCUTS; i++) XDestroyWindow(dpy, shortcut[i]);
    menu_clear(&menu_logo);
    menu_clear(&menu_machine);
    menu_clear(&menu_desktop);
    menu_clear(&menu_window);
    menu_clear(&menu_quit);
}

void desktop_press(const XButtonEvent *e)
{
    if (e->window == root) {
        if (e->subwindow) return;  /* ほかのプログラムのウィンドウの上で押された */
        if (e->button == Button3) menu_open(&menu_desktop, e->x_root, e->y_root);
        return;
    }
    /* ほかのボタンを押したまま外に出て押すと、外の座標で届く */
    if (e->x < 0 || e->y < 0 || e->x >= CELL_W * scale) return;
    for (int i = 0; i < SHORTCUTS; i++)
        if (e->window == shortcut[i]) {
            shortcut_press(i, e);
            return;
        }
    if (e->window == tray) {
        tray_press(e);
        return;
    }
    int cell = e->y / scale / CELL_H;
    if (e->button == Button3) {
        if (cell == 0) menu_open(&menu_logo, e->x_root, e->y_root);
        if (cell == 1) menu_open(&menu_machine, e->x_root, e->y_root);
    } else if (e->button == Button1 && cell == 2) {
        if (e->x / scale <= 21) client_raise_last();
        else client_lower_first();
    } else if (e->button == Button1 && cell == 3) {
        client_go_desk((e->x / scale > 21) + 2 * (e->y / scale - 3 * CELL_H > 14), false);
    }
}

/* キーボードでメニューを開く。0 は SX のロゴ、1 は X68000 本体、2 は背景 */
void desktop_menu_keys(int which)
{
    const Menu *m[] = {&menu_logo, &menu_machine, &menu_desktop};
    menu_open_keys(m[which], false, 0);
}

/* 「終了」を選んだら、どう終わるかを選ぶメニューを、システムメニューと同じ位置に開く */
void desktop_quit_menu(void)
{
    menu_open_system(&menu_quit);
}

/* 左端のアイコンのあるモニターなら、その右端。それ以外は、モニターの左端 */
int desktop_launcher_right(Rect m)
{
    Rect l = monitor_at(0, 0);
    return m.x == l.x && m.y == l.y ? l.x + CELL_W * scale : m.x;
}

void desktop_window_menu(Client *c, int rx, int ry, bool keys)
{
    menu_clear(&menu_window);
    if (c->hidden) {
        menu_add(&menu_window, "ウィンドウを出す", ACT_WINDOW, NULL);
        if (menu_window.n) menu_window.item[0].win = c->win;
        menu_add(&menu_window, "閉じる", client_blocked(c) ? ACT_DISABLED : ACT_CLOSE, NULL);
        menu_open(&menu_window, rx, ry);
        return;
    }
    if (!c->fixed) {
        static const char *const label[] = {"元の大きさに戻す", "画面全体に広げる", "左半分に広げる", "右半分に広げる"};
        for (Fill how = FILL_NONE; how <= FILL_RIGHT; how++) {  /* いまの状態にする項目は出さない */
            if (how == c->maximized) continue;
            const int n = menu_window.n;
            menu_add(&menu_window, label[how], ACT_MAXIMIZE, NULL);
            if (menu_window.n > n) menu_window.item[n].win = how;  /* 開いている間に変わっても、表示のとおりにする */
        }
    }
    menu_add(&menu_window, "隠す", ACT_HIDE, NULL);
    menu_add(&menu_window, "閉じる", ACT_CLOSE, NULL);
    if (keys) menu_open_keys(&menu_window, true, 0);
    else menu_open(&menu_window, rx, ry);
}

pid_t spawn(const char *cmd)
{
    pid_t p = fork();
    if (p) return p;
    sigset_t none;
    sigemptyset(&none);
    sigprocmask(SIG_SETMASK, &none, NULL);
    setsid();
    execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
    _exit(127);
}
