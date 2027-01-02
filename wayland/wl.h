#ifndef SXW_WL_H
#define SXW_WL_H
/* Wayland 版。src/ のウィンドウマネージャを、そのまま Wayland のコンポジタの中で動かす。

   xlib.c    src/ が使う Xlib の関数を、wlroots の scene に対して実装する。X サーバーとは通信しない
   server.c  画面、アプリのウィンドウ (xdg-shell と Xwayland)、layer-shell、画面のロックなど
   input.c   キーボードとポインター。X のグラブと同じ順番で、ウィンドウマネージャかアプリに渡す
   ime.c     日本語入力 (text-input と input-method) の中継

   座標は論理ドット。拡大は wlroots が画面ごとにするので、src/ の scale は、設定の app-scale がなければ 1 になる。 */
#include <wayland-server-core.h>
#include <wlr/backend.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_keyboard.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_pointer.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/xwayland.h>
#include <xkbcommon/xkbcommon.h>
#include "../src/sxw.h"

/* ---- 共通 ---- */

typedef struct View View;
typedef struct XWin XWin;

/* 画素の並び。wlroots に渡せる */
typedef struct {
    struct wlr_buffer base;
    uint32_t *data;     /* w×h。ARGB か XRGB */
    uint32_t format;
} Pixels;
Pixels *pixels_new(int w, int h, bool alpha);

/* アプリのウィンドウ 1 つ。xdg と x11 のどちらかだけが NULL でない */
struct View {
    struct wl_list link;
    struct wlr_xdg_toplevel *xdg;
    struct wlr_xwayland_surface *x11;
    struct wlr_scene_tree *tree;      /* 左上が、ウィンドウの中身の左上になる */
    struct wlr_scene_tree *content, *popups;
    Window id;                        /* 開いている間の、xlib.c での番号。閉じていれば None */
    bool bare;                        /* 枠を付けない */
    int x, y, w, h;                   /* ウィンドウマネージャが決めた位置と大きさ */
    int sent_x, sent_y, sent_w, sent_h;
    bool sent, force;                 /* force: 変わらなくても知らせる */
    int min_w, min_h, max_w, max_h;
    int seen_w, seen_h;               /* アプリが最後に描いた大きさ */
    bool activated, full;
    struct wl_listener map, unmap, commit, destroy, associate, dissociate, configure, geometry, title, app_id, parent,
        hints, type, decorations, strut, override, move, resize, maximize, fullscreen, minimize, menu, activate, close;
};

typedef struct {
    struct wl_list link;
    struct wlr_output *out;
    struct wlr_scene_output *scene;
    struct wlr_box full, usable;      /* 画面全体と、パネルを除いた範囲 */
    struct wl_listener frame, state, destroy;
    bool off;                         /* wayland_blank で消した */
} Output;

typedef struct {
    struct wl_display *display;
    struct wl_event_loop *loop;
    struct wlr_session *session;      /* 端末から直接動かしているときだけ */
    struct wlr_scene *scene;
    struct wlr_output_layout *layout;
    struct wlr_seat *seat;
    struct wlr_cursor *cursor;
    struct wlr_xwayland *xwayland;
    struct wl_list views, screens;
    /* 重なりの層。奥から順に並ぶ */
    struct wlr_scene_tree *wall, *background, *bottom, *stack, *top, *popup, *overlay, *over, *ime, *drag, *lock;
    struct wlr_scene_tree *limbo;     /* 開いていないウィンドウの置き場所 */
    bool locked;
    bool dirty;                       /* ウィンドウの位置や重なりが変わった */
    bool focus_dirty;
    bool order_dirty;                 /* 重なり順が変わった */
} Server;
extern Server sv;

/* ---- xlib.c ---- */

typedef struct Piece Piece;

struct XWin {
    struct wl_list link;
    Window id;
    XWin *parent;
    int x, y, w, h;
    bool mapped, override, input_only, dead;
    bool no_input;                    /* クリックを下に通す */
    long mask;
    struct wlr_scene_tree *tree, *paint;
    struct wl_list pieces;            /* 描いた絵。Piece の並び */
    XRectangle *shape;                /* 形。NULL なら四角 */
    int nshape;
    bool has_bg;
    uint32_t bg;
    struct wl_list props;
    bool button_grab;                 /* XGrabButton */
    uint32_t *pix;                    /* Pixmap の中身 */
    /* アプリのウィンドウ */
    View *view;
    XSizeHints hints;
    Window transient;
    char *name, *class;
    bool input;
    bool covered;                     /* アプリの絵が、ウィンドウの全体を覆っている */
    pid_t pid;
    uintptr_t owner;                  /* 同じアプリかどうかを比べる値 */
};

XWin *x_find(Window id);
void x_origin(const XWin *w, int *x, int *y);
Time x_now(void);
void x_post(XEvent e);
void x_open(View *v, int x, int y, int w, int h);  /* v->id を決める。XWin の中身を埋めてから x_request_map を呼ぶ */
void x_request_map(View *v);
void x_gone(View *v);
void x_prop_changed(Window id, Atom a);
void x_message(Window id, Atom type, long a, long b, long c, long d);
void x_covered(XWin *w, bool on);
void x_set_root_size(void);
void x_screens_changed(void);
/* グラブ。input.c が見る */
typedef struct {
    bool pointer, keyboard;           /* XGrabPointer、XGrabKeyboard */
    Window focus;
} XState;
extern XState xs;
bool x_key_grabbed(KeyCode k, unsigned int mods);
bool x_events(void);

/* ---- server.c ---- */

typedef struct { char name[64]; Rect r; int mm_w, mm_h; } Monitor;
bool sv_start(void);
void sv_stop(void);
void sv_flush(void);
int sv_monitors(Monitor **m);
void sv_state(View *v, bool max, bool half, bool full, bool active, bool hidden);
void sv_close(View *v);
void sv_wallpaper(const uint32_t *tile, int w, int h);
void sv_arrow(Pixels *p);
void sv_show_arrow(void);
int sv_loop_fd(void);
bool sv_surface_at(struct wlr_surface *s, int *x, int *y);
void sv_layer_clicked(struct wlr_surface *s);
struct wlr_surface *sv_lock_surface(void);
bool sv_wake(bool moved);             /* wayland_blank で消した画面を点ける。点けたら true */

/* ---- input.c ---- */

void input_start(struct wlr_backend *b);
void input_stop(void);
void input_step(void);                /* 届いた操作を、X のイベントができるまで処理する */
void input_rebase(void);              /* ポインターの下が変わったかもしれない */
void input_check_idle(void);
void input_focus(struct wlr_surface *s);
void input_grab_changed(void);
void input_allow(bool replay);
void input_query(int *x, int *y, unsigned int *mask);
struct xkb_keymap *input_keymap(void);
unsigned int input_button(void);      /* 押されているボタン。なければ 1 */

/* ---- ime.c ---- */

void ime_start(void);
void ime_stop(void);
bool ime_key(struct wlr_keyboard *kb, uint32_t time, uint32_t key, uint32_t state);  /* 日本語入力に渡したら true */
bool ime_modifiers(struct wlr_keyboard *kb, struct wlr_keyboard_modifiers *m);
bool ime_owns(struct wl_client *c);   /* 日本語入力のプログラムか */
void ime_moved(void);

#define LISTEN(signal, listener, fn) ((listener)->notify = (fn), wl_signal_add((signal), (listener)))
#define UNLISTEN(listener) (wl_list_remove(&(listener)->link), wl_list_init(&(listener)->link))
#endif
