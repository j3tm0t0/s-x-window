#ifndef SXW_H
#define SXW_H
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

#define VERSION "0.2.0"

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

/* 広げ方。番号は、画面を登録するファイルにも書く */
typedef enum { FILL_NONE, FILL_ALL, FILL_LEFT, FILL_RIGHT } Fill;  /* 広げていない、画面全体、左半分、右半分 */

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
    Fill maximized;
    bool fullscreen;
    Rect normal;           /* 全画面表示にする前の x, y, w, h */
    bool fixed;            /* サイズを変えられない */
    bool shown_active;     /* _NET_WM_STATE_FOCUSED を付けてある */
    long strut[12];        /* パネルが画面の端に確保する幅 (_NET_WM_STRUT_PARTIAL) */
    int old_border;
    int dx, dy;            /* 起動する前の位置に戻すための差。動かしたら 0 にする */
    bool unmoved;          /* 起動する前から開いていて、まだ動かしていない */
    XSizeHints hints;
    bool input_hint, take_focus, delete_window, dialog, modal, undecorated;
    bool was_unmanaged;    /* 前に種類を調べたときの unmanaged_type */
    bool unmanaged_type;   /* DOCK、DESKTOP、SPLASH、NOTIFICATION。アクティブにしない */
    enum { LAYER_DESKTOP, LAYER_NORMAL, LAYER_DOCK, LAYER_FULL, LAYER_NOTIFY } layer;
    Window group;
    unsigned long serial;  /* 開いた順番 */
    char *title;
    int ignore_unmap;
    bool mapped;           /* 枠を画面に出してある */
    unsigned long hidden;  /* 隠した順番。0 なら隠していない */
    int desk;              /* 置いてある画面 (0 から)。負なら、どの画面にも出す */
    int circle;            /* 遮り合っている組の番号 */
    int order, low;        /* 組を求めるときの作業用 */
    bool on_chain;
    struct Client *below;
    bool visited;          /* 代わりのモーダルなウィンドウを探すときの作業用 */
    Client *redirect;
    Time asked;            /* 閉じると、同じ接続のほかのウィンドウも閉じると知らせた時刻 */
    bool shaped;           /* 四角でない形を持つ (SHAPE) */
    bool grabbed;          /* 枠でボタンをグラブしている */
    int sdx, sdy;          /* 最大化する前の dx、dy */
    Rect home;             /* 広げた先のモニター */
    Atom home_name;        /* その名前 */
    bool homed;            /* 次に広げるとき、home にあるモニターを使う */
    bool filled;           /* 最大化した位置から動かしていない */
    bool normal_filled;    /* 全画面表示にする前の filled */
    bool rehinted;         /* 最大化している間に WM_NORMAL_HINTS が変わった */
    bool sunmoved;         /* 最大化する前の unmoved */
    int mx, my;            /* client_arrange の作業用 */
    int rank;              /* 種類による重なり順の前後。client_rank_all で計算する */
    int last_layer;        /* 終了するときの作業用 */
    bool mark;             /* 重なり順を替えるときの作業用 */
    bool close_down;       /* クローズボタンが押された表示になっている */
};

/* main.c */
extern Display *dpy;
extern Window root;
extern Window no_focus;    /* どのアプリにもキー入力を渡さないときに、フォーカスを置くウィンドウ */
extern int screen, scale, screen_w, screen_h;
extern Client *clients;    /* 先頭が最前面 */
extern Client *active;     /* 最前面のウィンドウか、その祖先 */
extern Time last_time;
Time server_time(void);
#define ATOMS(X) \
    X(WM_PROTOCOLS) X(WM_DELETE_WINDOW) X(WM_TAKE_FOCUS) X(WM_STATE) X(UTF8_STRING) X(_NET_WM_NAME) \
    X(_NET_WM_WINDOW_TYPE) X(_NET_WM_STATE) X(_NET_WM_STATE_MODAL) X(_NET_WM_WINDOW_TYPE_NORMAL) \
    X(_NET_WM_WINDOW_TYPE_UTILITY) X(_NET_WM_WINDOW_TYPE_TOOLBAR) X(_NET_WM_WINDOW_TYPE_MENU) \
    X(_NET_WM_WINDOW_TYPE_DIALOG) X(_NET_WM_WINDOW_TYPE_DOCK) X(_NET_WM_WINDOW_TYPE_DESKTOP) \
    X(_NET_WM_WINDOW_TYPE_SPLASH) X(_NET_WM_WINDOW_TYPE_NOTIFICATION) X(_MOTIF_WM_HINTS) X(_NET_FRAME_EXTENTS) \
    X(_SXW_SAVED) X(_NET_SUPPORTED) X(_NET_SUPPORTING_WM_CHECK) X(_NET_CLIENT_LIST) X(_NET_CLIENT_LIST_STACKING) \
    X(_NET_ACTIVE_WINDOW) X(_NET_NUMBER_OF_DESKTOPS) X(_NET_CURRENT_DESKTOP) X(_NET_DESKTOP_GEOMETRY) \
    X(_NET_DESKTOP_VIEWPORT) X(_NET_WORKAREA) X(_NET_CLOSE_WINDOW) X(_NET_REQUEST_FRAME_EXTENTS) \
    X(_NET_WM_MOVERESIZE) X(_NET_WM_STRUT) X(_NET_WM_STRUT_PARTIAL) X(_NET_WM_USER_TIME) \
    X(_NET_WM_USER_TIME_WINDOW) X(_NET_WM_ALLOWED_ACTIONS) X(_NET_WM_ACTION_MOVE) X(_NET_WM_ACTION_RESIZE) \
    X(_NET_WM_ACTION_MAXIMIZE_HORZ) X(_NET_WM_ACTION_MAXIMIZE_VERT) X(_NET_WM_ACTION_FULLSCREEN) \
    X(_NET_WM_ACTION_CLOSE) X(_NET_WM_STATE_FULLSCREEN) X(_NET_WM_STATE_MAXIMIZED_VERT) \
    X(_NET_WM_STATE_MAXIMIZED_HORZ) X(_NET_WM_STATE_FOCUSED) \
    X(_NET_WM_STATE_HIDDEN) X(_NET_WM_DESKTOP) X(_NET_WM_ACTION_CHANGE_DESKTOP) X(_NET_WM_ACTION_MINIMIZE) X(WM_CHANGE_STATE)
#define X(n) extern Atom n;
ATOMS(X)
#undef X
Rect monitor_at(int x, int y);
Atom monitor_name(Rect r);
bool monitor_named(Atom name, Rect *r);
bool monitor_shows(int x, int y, int w, int keep);
Rect work_area(Rect m);    /* m からパネルの分を除いた領域 */
void trap_errors(void);
void window_menu_gone(const Client *c);
void window_menu(Client *c, int rx, int ry, bool keys);
void restart(void);
void hold_cancel(void);
bool untrap_errors(void);  /* 囲んだ範囲でエラーが起きていれば true */

/* draw.c */
extern unsigned long pixel[NCOLORS];
extern Cursor cursor_arrow;
void draw_init(void);
void draw_color(int i, int r, int g, int b);
const char *font_load(const char *path);
Canvas canvas_new(int w, int h, enum color c);
void canvas_free(Canvas *c);
void fill(Canvas *c, int x0, int y0, int x1, int y1, enum color col);  /* 両端を含む */
void dot(Canvas *c, int x, int y, enum color col);
int text_width(const char *utf8);
int text_next(const char **utf8);
void text(Canvas *c, int x, int y, int max_w, const char *utf8, enum color col);
bool text_half(Canvas *c, int x, int y, uint32_t u, enum color col);
void blit(const Canvas *c, Drawable d, int px, int py, int pad);

/* frame.c */
#define TITLE_H 22
#define DIALOG_TITLE_H 23
#define BAR_H 19
typedef enum { PART_NONE, PART_TITLE, PART_CLOSE, PART_SIZE, PART_EDGE } Part;
Extents frame_extents(const Client *c);
void frame_draw(const Client *c);
void frame_shape(const Client *c);
Part frame_part(const Client *c, int px, int py);

/* ewmh.c */
void ewmh_init(Window w);
void ewmh_tini(bool restarting);
void ewmh_adopted(void);
void ewmh_geometry(void);
void ewmh_lists(void);
void ewmh_active(void);
void ewmh_state(Client *c);
void ewmh_desk(void);                     /* いまの画面の番号 */
void ewmh_client_desk(const Client *c);
int ewmh_wanted_desk(Window w, int otherwise);  /* アプリか前のウィンドウマネージャが指定した画面 */
void ewmh_actions(const Client *c);
void ewmh_message(const XClientMessageEvent *e);

/* client.c */
long *get_prop(Window w, Atom prop, Atom type, unsigned long *n);
void client_rank_all(void);
void client_guess_extents(Window w);
void client_set_maximized(Client *c, Fill how);
void client_fill(Client *c, Fill how, const Rect *home);  /* 動かしてあれば、広げ直す。home が NULL なら、いまのモニターに広げる */
Rect client_fill_rect(Client *c, Fill how, Rect home);
Rect client_saved_place(const Client *c);  /* 登録する位置と、中身の大きさ */
void client_set_fullscreen(Client *c, bool on);
void client_set_modal(Client *c, bool on);
void client_screen_changed(void);         /* モニターやパネルが変わったとき、置き直す */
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
void client_reachable(int fw, int *x, int *y);
void client_keep_reachable(Client *c);    /* タイトルバーをつかめる位置まで戻す */
void client_place(Client *c, int x, int y, int w, int h);
void client_constrain(const Client *c, int min_w, int *w, int *h);
void client_limit(Client *c, int min_w, int *w, int *h);
bool aspect_valid(const XSizeHints *s);
void client_close(Client *c, Time when);
bool client_has_siblings(const Client *c);
void client_send_configure(const Client *c);
void client_configure_request(XConfigureRequestEvent *e);
void client_property(Client *c, Atom a);

void client_raise_last(void);             /* 一番後ろのウィンドウを最前面に出す */
void client_lower_first(void);            /* 最前面のウィンドウを、親子をまとめて一番後ろに下げる */
void client_close_all(void);
void client_hide(Client *c);              /* 親子などと一緒に、画面から隠す */
#define DESKS 4
extern int desk_now;                      /* いまの画面 */
bool client_shown(const Client *c);       /* いまの画面に出すものか */
void client_go_desk(int desk, bool bring);  /* 画面を切り替える。bring なら、アクティブなウィンドウも一緒に移す */
void client_send_desk(Client *c, int desk);  /* c を、親子などと一緒に、別の画面へ移す。負なら、どの画面にも出す */
void client_show_last(void);              /* 最後に隠したものを出す */
Client *client_hidden_after(unsigned long at);  /* at より後に隠したもののうち、最初のもの。ほかのものと一緒に出る子は除く */
void client_arrange(void);                /* 重なりをずらして並べ直す */
void client_tile(void);                   /* 重ならないように敷き詰める */

/* menu.c */
long long now_ms(void);
typedef enum {
    ACT_SEPARATOR, ACT_DISABLED, ACT_EXEC, ACT_END, ACT_ABOUT, ACT_CLOSE_ALL, ACT_RESTART, ACT_QUIT, ACT_LOGOUT, ACT_SUSPEND, ACT_ARRANGE, ACT_TILE,
    ACT_MAXIMIZE, ACT_HIDE, ACT_CLOSE, ACT_WINDOW,
} Action;
typedef struct { char *label; Action act; char *cmd; Window win; } MenuItem;
typedef struct { MenuItem *item; int n; } Menu;
void menu_add(Menu *m, const char *label, Action act, const char *cmd);
void menu_clear(Menu *m);
bool menu_active(void);
void menu_open(const Menu *m, int rx, int ry);
void menu_raise(void);
void menu_close(void);
void menu_open_system(const Menu *m);
bool menu_open_keys(const Menu *m, bool center, int sel);
void menu_hold(void);
const MenuItem *menu_key(KeySym k);
void menu_press(unsigned int button, int rx, int ry);
void menu_motion(int rx, int ry);
void menu_passed(int rx, int ry);
const MenuItem *menu_release(unsigned int button, int rx, int ry);
void menu_expose(Window w);
int menu_timeout(void);
void menu_tick(void);

/* desktop.c */
extern Window launcher;
#define SHORTCUTS 2
extern Window shortcut[SHORTCUTS];         /* 左端の下にある、ホームとごみ箱 */
extern Window tray;                        /* 隠したウィンドウのアイコン。左端のアイコンのすぐ下に並べる */
void desktop_tray(void);                   /* いまの状態に合わせる */
bool desktop_owns(Window w);
void desktop_init(void);
void desktop_place(void);
void desktop_clear_launcher(int w, int *x, int y);
void desktop_tini(void);
void desktop_expose(Window w);
void desktop_press(const XButtonEvent *e);
void desktop_window_menu(Client *c, int rx, int ry, bool keys);
void desktop_menu_keys(int which);
void desktop_quit_menu(void);  /* 「終了」の選択肢 */
int desktop_launcher_right(Rect m);
pid_t spawn(const char *cmd);  /* 実行したプロセス。できなければ -1 */

/* config.c */
typedef struct {
    int scale;             /* 0 なら画面に合わせる */
    int app_scale;         /* Wayland 版で、アプリを拡大する倍率。0 なら scale と同じ */
    bool announce;         /* 倍率をアプリに知らせる */
    bool beside;           /* 最大化するとき、左端のアイコンを避ける */
    bool snap;             /* 画面の端までドラッグしたとき、広げる */
    Menu apps, desktop, startup;
} Config;
extern Config conf;
void config_load(const char *path);

/* keys.c */
const char *keys_bind(const char *key, const char *action, const char *cmd);
void keys_defaults(void);
void keys_grab(void);
void keys_client_gone(const Client *c);
const MenuItem *keys_press(XKeyEvent *e);
void keys_release(XKeyEvent *e);
bool keys_menu_closed(const MenuItem *it);
bool keys_handles_power(void);  /* XF86PowerOff に操作を割り当ててある */

/* power.c */
void power_update(void);
bool power_wake_press(void);
bool power_can_suspend(void);
void power_suspend(void);  /* スリープできなければ、画面をロックして消す */
bool power_inhibited(Time time);  /* その時刻に、logind の電源ボタンの処理を止めていた */
bool power_defers(Time time);     /* その時刻の電源ボタンは logind に任せる */
int power_fd(void);
bool power_systemd(void);  /* systemd が動いている */
void power_tick(void);
void keys_end_switch(void);
void power_reaped(pid_t pid, int status);
void power_tini(void);

/* xsettings.c */
double xft_dpi(void);
void xsettings_init(void);
bool xsettings_lost(Window w);
void xsettings_tini(void);

/* volume.c */
void volume_change(int dir);  /* 1 で上げ、-1 で下げ、0 で消音を切り替える */
void volume_reaped(pid_t pid, int status);
int volume_timeout(void);
void volume_tick(void);
void volume_raise(void);
void volume_raise_over(Window w);  /* w が開いたとき */
void volume_expose(Window w);
void volume_tini(void);

/* session.c */
#define SESSION_FROM "SXW_FROM_STARTUP"    /* startup から起動したプロセスの環境変数 */
#define SESSION_SIGNAL SIGRTMIN            /* ダイアログが送ると、いまの画面を登録する */
#define SESSION_SAVED "_SXW_SCREEN_SAVED"  /* 登録したかどうかを、ダイアログに返す */
void session_settings(bool *always, bool *at_exit);
bool session_set(bool always, bool at_exit);
void session_restore(void);
bool session_save(void);
void session_changed(void);              /* ウィンドウを開いたり、動かしたりした */
void session_startup(pid_t pid);           /* 設定ファイルの startup のプロセス */
void session_carry(bool out);              /* それを、再起動の前後で引き継ぐ */
int session_ask(Window w);
void session_request(Window w);
void session_ending_by(pid_t pid);       /* 電源を切るなどのコマンドのプロセス */
void session_reaped(pid_t pid, int status);
void session_ending(void);               /* このあと、アプリが順に終わっていく */
void session_goes_on(void);              /* 電源が切れずに、まだ使っている */
void session_exit(void);
bool session_bundled(Window w);           /* 付属アプリのウィンドウか */
int session_timeout(void);
void session_tick(void);
typedef struct { Rect r; Fill maximized; int desk; } Place;
bool session_claim(Window w, Place *p);  /* 開いたウィンドウの、登録してある位置 */

/* app.c */
typedef enum { APP_NORMAL, APP_DIALOG, APP_BARE } AppFrame;  /* ふつうの枠、ダイアログの枠、枠なし */
int app_main(const char *name, const char *arg);  /* その名前のアプリがなければ -1 */
Window app_window(const char *name, const char *title, int w, int h, AppFrame frame);
void app_title(Window w, const char *s);
void app_resizable(Window win, int w, int h);
void app_shape(Window w, const Rect *r, int n);
bool app_event(XEvent *e, int ms);
bool app_closed(const XEvent *e);
void app_move(const XButtonEvent *e);
bool app_in(const Rect *r, int px, int py);  /* px と py は画素、r は論理ドット */
Time app_time(const XEvent *e);
void app_copy(Window w, const char *s, Time t);
void app_hand_over(Window from, Window to);
typedef enum { FETCH_OK, FETCH_REFUSED, FETCH_TIMEOUT, FETCH_BIG } FetchStatus;
typedef struct {
    char *data;            /* 32 ビットのものは long の並び。末尾に 0 を足してある */
    size_t len;
    Atom type;
    int format;
} Fetched;
FetchStatus app_fetch(Window w, Atom target, size_t max, Time t, Fetched *f);
FetchStatus app_fetch_text(Window w, size_t max, Time t, Fetched *f);
char *app_paste(Window w, Time t);
extern bool (*app_meanwhile)(void);       /* クリップボードの返事を待つ間に呼ぶ。待つのをやめるなら false を返す */
bool app_clipboard(const XEvent *e);

/* widget.c */
typedef struct {
    Rect r;                /* 幅は 16。右と下に 2 ドットの影が付く */
    int total, page, pos;  /* 全体の行数、見えている行数、先頭の行 */
    enum { SCROLL_IDLE, SCROLL_UP, SCROLL_DOWN, SCROLL_PAGE_UP, SCROLL_PAGE_DOWN, SCROLL_DRAG } held;
    int grab, y;           /* つまみを押した位置 (つまみの上端から)、いまの位置 */
    int pressed_y;
    long long next;        /* 押し続けたときに、次に動かす時刻 */
} Scroll;
#define SCROLL_W 16
void scroll_draw(Canvas *v, const Scroll *s);
void scroll_to(Scroll *s, int pos);
bool scroll_event(Scroll *s, const XEvent *e);  /* このイベントを使ったら true */
int scroll_wait(const Scroll *s);
bool scroll_repeat(Scroll *s);
void app_button(Canvas *v, const Rect *r, const char *label, bool down);
void app_switch(Canvas *v, int x, int y, bool on);  /* 32×9 */
void app_text(Canvas *v, int x, int y, const char *s);
void app_groove(Canvas *v, int x0, int y0, int x1, int y1);
const char *app_wrap(const char *s, const char *end, int w);
void app_line(Canvas *v, int x, int y, const char *s, const char *end, enum color c);
int app_key(const XEvent *e, char *s, int n, KeySym *k);
void app_input(Window w);
typedef struct { char s[1024]; size_t at; bool all; } Field;  /* 1 行の入力欄。all: 全体を選んでいる */
void field_set(Field *f, const char *s);
void field_insert(Field *f, const char *s);
bool field_key(Field *f, Window w, const XEvent *e);
void field_draw(Canvas *v, const Rect *r, const Field *f, bool focus);
void field_press(Field *f, const Rect *r, int px);

/* types.c */
#define ICON_W 45
#define ICON_H 30
#define TYPE_NAME 16
#define TYPE_COMMAND 512
typedef struct {
    char command[TYPE_COMMAND];             /* 空なら xdg-open で開く。ファイルは最後に足す */
    bool drawn;                             /* 絵がある */
    unsigned char dot[ICON_H][ICON_W];
} Type;
void make_parents(const char *path);
bool types_dir(char *s, size_t n);
bool type_name(char *out, const char *ext);
const char *type_of(const char *file);
bool type_load(const char *ext, Type *t);
bool type_save(const char *ext, const Type *t);
bool type_remove(const char *ext);
bool type_step(const char *ext, int by, char *out);

/* panel.c、iconmnt.c */
int panel_main(void);
int iconmnt_main(const char *ext);

/* console.c */
int console_main(const char *command);

/* edit.c */
int edit_main(const char *path);

/* icons.c */
void draw_box(Canvas *v, int x0, int y0, int x1, int y1, enum color face);
void draw_paper(Canvas *v, int x, int y);
void draw_home(Canvas *v, int x, int y);
void draw_cleaner(Canvas *v, int x, int y);

/* dialog.c */
int app_ask(Window parent, const char *title, const char *msg, Field *f, const char *const *buttons, void (*redraw)(void));
void app_tell(Window parent, const char *title, const char *msg, void (*redraw)(void));
const MenuItem *app_menu(const Menu *m, const XEvent *e);
bool app_run(const char *const *argv);

/* 付属アプリ */
int about_main(void);
int drives_main(void);
int files_main(const char *path);
int trash_main(void);
int startscreen_main(void);
int screenstate_main(void);
int calc_main(void);
int chars_main(void);
int clipboard_main(void);
int clock_main(void);
int meminfo_main(void);

/* xid.c */
int same_client(Display *d, XID a, XID b);

/* drag.c */
bool drag_active(void);
bool drag_still(void);
#define SLOP 3  /* 押してからこれだけ動くまでは、動かしたとみなさない (論理ドット) */
void drag_start(Client *c, Part part, int rx, int ry);
void drag_start_keys(Client *c, bool resize);
bool drag_key(KeySym k, unsigned int state);
void drag_pointer(int rx, int ry);
void drag_release(unsigned int button, int rx, int ry);
void drag_request(Client *c, long rx, long ry, long dir, long button);  /* _NET_WM_MOVERESIZE */
void drag_motion(int rx, int ry);
void drag_passed(int rx, int ry);
void drag_end(int rx, int ry);
void drag_cancel(void);
void drag_check(void);
void drag_forget_click(void);
void drag_refresh(Client *c);
void drag_client_gone(const Client *c);

#ifdef SXW_WAYLAND
/* Wayland 版 (wayland/)。X 版のソースのうち、差し替えが要るところから呼ぶ */
int wayland_app(char **argv);              /* 付属アプリは X 版の実行ファイルを起動する */
const char *wayland_x_program(void);       /* X 版の実行ファイル */
int wayland_scale(int want, int app);      /* 枠などとアプリの倍率。0 なら画面に合わせる。自分で拡大して描く倍率を返す */
void wayland_clip(Rect m, int *l, int *t, int *r, int *b);  /* モニター m の、layer-shell のパネルを除いた範囲 */
void wayland_blank(void);                  /* 画面をロックして消す */
pid_t wayland_reap(int *status);           /* 終わった子。Xwayland は wlroots に任せる */
void config_reset(void);                   /* 設定を既定に戻す。プロセスを替えずに読み直すため */
void keys_reset(void);
void draw_reset(void);
#endif
#endif
