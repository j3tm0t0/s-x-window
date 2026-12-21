#ifndef SXW_H
#define SXW_H
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <stdbool.h>
#include <stdint.h>

#define VERSION "0.1.0"

/* 画面の部品は、SX-Window と同じ寸法 (論理ドット) の Canvas に描き、
   画面に送るときに scale 倍する。クライアントの大きさと位置は画面の画素で持つ。 */

enum color { K, D, L, W, G, NCOLORS };

typedef struct {
    int w, h;
    uint8_t *p;
} Canvas;

typedef enum {
    FRAME_NORMAL,  /* サイズを変えられる */
    FRAME_FIXED,   /* サイズを変えられない */
    FRAME_DIALOG,
    FRAME_NONE,    /* 枠を付けない */
} FrameType;

typedef struct { int l, r, t, b; } Extents;
typedef struct { int x, y, w, h; } Rect;

typedef struct Client Client;
struct Client {
    Window win, frame;
    Client *next;          /* 重なり順。先頭が最前面 */
    Window transient_for;
    struct Client *parent;  /* client.c の parent_of を通して見る */
    bool looped;           /* parent_of の作業用 */
    FrameType type;
    int x, y, w, h;        /* 枠の左上の位置と、クライアントの大きさ (画素) */
    Rect saved;            /* 最大化する前の x, y, w, h */
    bool maximized;
    int old_border;
    int dx, dy;            /* 起動する前の位置に戻すための差。動かしたら 0 にする */
    bool unmoved;          /* 起動する前から開いていて、まだ動かしていない */
    XSizeHints hints;
    bool input_hint, take_focus, delete_window, dialog, modal, undecorated;
    bool unmanaged_type;   /* DOCK、DESKTOP、SPLASH、NOTIFICATION。アクティブにしない */
    enum { LAYER_DESKTOP, LAYER_NORMAL, LAYER_DOCK, LAYER_NOTIFY } layer;
    Window group;
    unsigned long serial;  /* 開いた順番 */
    char *title;
    int ignore_unmap;
    bool mapped;
    bool visited;          /* 代わりのモーダルなウィンドウを探すときの作業用 */
    Client *redirect;
    Time asked;            /* 閉じると、同じ接続のほかのウィンドウも閉じると知らせた時刻 */
    bool shaped;           /* 四角でない形を持つ (SHAPE) */
    bool grabbed;          /* 枠でボタンをグラブしている */
    int sdx, sdy;          /* 最大化する前の dx、dy */
    bool filled;           /* 最大化した位置から動かしていない */
    bool rehinted;         /* 最大化している間に WM_NORMAL_HINTS が変わった */
    bool sunmoved;         /* 最大化する前の unmoved */
    int mx, my;            /* client_arrange の作業用 */
    int rank;              /* client_layer の作業用 */
    int last_layer;        /* 終了するときの作業用 */
    bool mark;             /* 重なり順を替えるときの作業用 */
    bool close_down;       /* クローズボタンが押された表示になっている */
};

/* main.c */
extern Display *dpy;
extern Window root;
extern Window no_focus;    /* どのアプリにもキー入力を渡さないときに、フォーカスを置くウィンドウ */
extern int screen, scale;
extern Client *clients;    /* 先頭が最前面 */
extern Client *active;     /* 最前面のウィンドウか、その祖先 */
extern Time last_time;
Time server_time(void);
extern Atom WM_PROTOCOLS, WM_DELETE_WINDOW, WM_TAKE_FOCUS, WM_STATE, UTF8_STRING, _NET_WM_NAME,
    _NET_WM_STATE, _NET_WM_STATE_MODAL, _NET_WM_WINDOW_TYPE, _NET_WM_WINDOW_TYPE_NORMAL, _NET_WM_WINDOW_TYPE_UTILITY,
    _NET_WM_WINDOW_TYPE_TOOLBAR, _NET_WM_WINDOW_TYPE_MENU, _NET_WM_WINDOW_TYPE_DIALOG, _NET_WM_WINDOW_TYPE_DOCK, _NET_WM_WINDOW_TYPE_DESKTOP,
    _NET_WM_WINDOW_TYPE_SPLASH, _NET_WM_WINDOW_TYPE_NOTIFICATION, _MOTIF_WM_HINTS, _NET_FRAME_EXTENTS, _SXW_SAVED;
Rect monitor_at(int x, int y);
bool monitor_shows(int x, int y, int w, int keep);
void trap_errors(void);
void window_menu_gone(const Client *c);
bool untrap_errors(void);  /* 囲んだ範囲でエラーが起きていれば true */

/* draw.c */
extern unsigned long pixel[NCOLORS];
extern Cursor cursor_arrow;
void draw_init(void);
Canvas canvas_new(int w, int h, enum color c);
void canvas_free(Canvas *c);
void fill(Canvas *c, int x0, int y0, int x1, int y1, enum color col);  /* 両端を含む */
void dot(Canvas *c, int x, int y, enum color col);
int text_width(const char *utf8);
void text(Canvas *c, int x, int y, int max_w, const char *utf8, enum color col);
void blit(const Canvas *c, Drawable d, int px, int py, int pad);

/* frame.c */
#define TITLE_H 22
#define DIALOG_TITLE_H 23
#define BAR_H 19
typedef enum { PART_NONE, PART_TITLE, PART_CLOSE, PART_SIZE } Part;
Extents frame_extents(const Client *c);
void frame_draw(const Client *c);
void frame_shape(const Client *c);
Part frame_part(const Client *c, int px, int py);

/* client.c */
int client_layer(const Client *c);
Client *client_by_window(Window w);       /* アプリのウィンドウか枠から探す */
void client_manage(Window w, bool existing);
void client_unmanage(Client *c, bool withdrawn);
void client_release_all(bool restarting);
void client_adopted(Window focus);
void client_focus_moved(void);
bool client_moved_away(const Client *c);
bool client_blocked(Client *c);           /* モーダルなウィンドウに遮られている */
void client_raise(Client *c);             /* 最前面に出してアクティブにする */
void client_lower(Client *c, bool next);
void client_focus_lost(const Client *c);
void client_focus_gained(Client *c);
void client_keep_reachable(Client *c);    /* タイトルバーをつかめる位置まで戻す */
void client_place(Client *c, int x, int y, int w, int h);
void client_constrain(const Client *c, int min_w, int *w, int *h);
void client_toggle_maximize(Client *c);
void client_screen_changed(void);         /* モニターが変わったとき、見える位置に置き直す */
void client_close(Client *c);
bool client_has_siblings(const Client *c);
void client_send_configure(const Client *c);
void client_configure_request(XConfigureRequestEvent *e);
void client_property(Client *c, Atom a);

void client_raise_last(void);             /* 一番後ろのウィンドウを最前面に出す */
void client_lower_first(void);            /* 最前面のウィンドウを、親子をまとめて一番後ろに下げる */
void client_close_all(void);
void client_arrange(void);                /* 重なりをずらして並べ直す */

/* menu.c */
typedef enum {
    ACT_SEPARATOR, ACT_DISABLED, ACT_EXEC, ACT_ABOUT, ACT_CLOSE_ALL, ACT_RESTART, ACT_QUIT, ACT_ARRANGE,
    ACT_MAXIMIZE, ACT_CLOSE,
} Action;
typedef struct { char *label; Action act; char *cmd; } MenuItem;
typedef struct { MenuItem *item; int n; } Menu;
void menu_add(Menu *m, const char *label, Action act, const char *cmd);
void menu_clear(Menu *m);
bool menu_active(void);
void menu_open(const Menu *m, int rx, int ry);
void menu_raise(void);
void menu_close(void);
void menu_press(unsigned int button, int rx, int ry);
void menu_motion(int rx, int ry);
const MenuItem *menu_release(unsigned int button, int rx, int ry);
void menu_expose(Window w);
int menu_timeout(void);
void menu_tick(void);

/* desktop.c */
extern Window launcher;
void desktop_init(void);
void desktop_place(void);
void desktop_clear_launcher(int w, int *x, int y);
void desktop_tini(void);
void desktop_expose(Window w);
void desktop_press(const XButtonEvent *e);
void desktop_window_menu(Client *c, int rx, int ry);
void spawn(const char *cmd);

/* about.c */
int about_main(void);

/* xid.c */
int same_client(Display *d, XID a, XID b);

/* drag.c */
bool drag_active(void);
void drag_start(Client *c, Part part, int rx, int ry);
void drag_motion(int rx, int ry);
void drag_end(int rx, int ry);
void drag_cancel(void);
void drag_check(void);
void drag_forget_click(void);
void drag_refresh(Client *c);
void drag_client_gone(const Client *c);
#endif
