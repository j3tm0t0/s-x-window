/* 音量キーの処理と、音量の表示。音量は wpctl で変え、終わるのを待たずにイベントの処理を続ける */
#define _GNU_SOURCE
#include "sxw.h"
#include <X11/extensions/shape.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define STEP 5        /* 1 回に変える量 (%) */
#define SHOW_MS 1500  /* 最後に変えてから消すまで */
#define SEGS 20       /* 目盛りの数 */
#define SEG_W 6
#define BAR_X 8
#define BAR_Y 22
#define BAR_W (2 + SEGS * (SEG_W + 1) + 1)
#define OW (BAR_X * 2 + BAR_W)
#define OH 40

static Window win;
static long long hide_at;
#define WAIT_MS 5000 /* wpctl 1 回あたり。全体でこれの回数倍より長くかかったら止める */
#define MAXQ 32

static int fd = -1;              /* 実行中の wpctl の出力 */
static pid_t child;
static long long kill_at;
static char out[256];
static size_t nout;
static int queue[MAXQ];          /* 実行中に押された操作。終わってから、押された順にまとめて実行する */
static int nqueue;
static enum { SHOW_LEVEL, SHOW_FAILED } shown;
static int level;                /* 0–100 */
static bool muted;

static void draw(void)
{
    Canvas v = canvas_new(OW, OH, L);
    fill(&v, 0, 0, OW - 1, OH - 1, K);
    fill(&v, 1, 1, OW - 2, OH - 2, W);
    fill(&v, 2, 2, OW - 2, OH - 2, D);
    fill(&v, 2, 2, OW - 3, OH - 3, L);
    if (shown == SHOW_FAILED) {
        text(&v, BAR_X, 14, OW - 2 * BAR_X, "音量を変えられない", K);
    } else {
        char s[16];
        text(&v, BAR_X, 5, OW, "音量", K);
        if (muted) snprintf(s, sizeof s, "消音");
        else snprintf(s, sizeof s, "%d%%", level);
        text(&v, OW - BAR_X - text_width(s), 5, OW, s, K);
        fill(&v, BAR_X, BAR_Y, BAR_X + BAR_W - 1, BAR_Y + 11, K);
        fill(&v, BAR_X + 1, BAR_Y + 1, BAR_X + BAR_W - 2, BAR_Y + 10, W);
        int on = (level * SEGS + 50) / 100;
        for (int i = 0; i < SEGS; i++) {
            int x = BAR_X + 2 + i * (SEG_W + 1);
            if (i < on) fill(&v, x, BAR_Y + 2, x + SEG_W - 1, BAR_Y + 9, muted ? L : D);
        }
    }
    blit(&v, win, 0, 0, 0);
    canvas_free(&v);
}

static void show(void)
{
    Window r, c;
    int px = 0, py = 0, wx, wy;
    unsigned int mask;
    XQueryPointer(dpy, root, &r, &c, &px, &py, &wx, &wy, &mask);
    Rect m = monitor_at(px, py);
    int x = m.x + (m.w - OW * scale) / 2, y = m.y + m.h * 3 / 4 - OH * scale / 2;
    if (!win) {
        XSetWindowAttributes a = {.override_redirect = True, .background_pixmap = None, .save_under = True,
                                  .event_mask = ExposureMask, .cursor = cursor_arrow};
        win = XCreateWindow(dpy, root, x, y, OW * scale, OH * scale, 0, CopyFromParent, InputOutput, CopyFromParent,
                            CWOverrideRedirect | CWBackPixmap | CWSaveUnder | CWEventMask | CWCursor, &a);
        /* 表示しているだけなので、押されたボタンは下のウィンドウに通す */
        XShapeCombineRectangles(dpy, win, ShapeInput, 0, 0, NULL, 0, ShapeSet, Unsorted);
    } else {
        XMoveWindow(dpy, win, x, y);
    }
    XMapRaised(dpy, win);
    draw();
    hide_at = now_ms() + SHOW_MS;
}

/* 操作を押された順に実行し、最後に音量を読む。op は正なら上げる幅、負なら下げる幅、0 なら消音の切り替え */
static void start(const int *ops, int n)
{
    static const char sink[] = "@DEFAULT_AUDIO_SINK@";
    char cmd[MAXQ * 112 + 64];
    size_t len = 0;
    int runs = 1;  /* 最後の get-volume */
    for (int i = 0; i < n; i++) {
        int op = ops[i];
        runs += op > 0 ? 2 : 1;
        if (!op)
            len += snprintf(cmd + len, sizeof cmd - len, "wpctl set-mute %s toggle && ", sink);
        else if (op > 0)  /* 上げるときは消音を解く */
            len += snprintf(cmd + len, sizeof cmd - len, "wpctl set-mute %s 0 && wpctl set-volume -l 1.0 %s %d%%+ && ",
                            sink, sink, op * STEP);
        else
            len += snprintf(cmd + len, sizeof cmd - len, "wpctl set-volume %s %d%%- && ", sink, -op * STEP);
    }
    snprintf(cmd + len, sizeof cmd - len, "wpctl get-volume %s", sink);
    int p[2];
    pid_t pid = -1;
    if (pipe2(p, O_CLOEXEC) == 0 && (pid = fork()) < 0) {
        close(p[0]);
        close(p[1]);
    }
    if (pid < 0) {  /* 実行できなければ、読めなかったときと同じにする */
        shown = SHOW_FAILED;
        nqueue = 0;
        show();
        return;
    }
    if (!pid) {
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, NULL);
        setpgid(0, 0);  /* 止めるときに、sh と wpctl をまとめて止める */
        dup2(p[1], 1);
        int null = open("/dev/null", O_WRONLY);
        if (null >= 0) dup2(null, 2);
        setenv("LC_ALL", "C", 1);
        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(127);
    }
    close(p[1]);
    fcntl(p[0], F_SETFL, O_NONBLOCK);
    fd = p[0];
    child = pid;
    nout = 0;
    kill_at = now_ms() + (long long)WAIT_MS * runs;
}

void volume_change(int dir)
{
    if (fd < 0) {
        start(&dir, 1);
        return;
    }
    /* 順番が入れ替わらないように、前の分が終わるのを待つ。同じ向きが続いたら 1 つにまとめる */
    if (dir && nqueue && queue[nqueue - 1] && (queue[nqueue - 1] > 0) == (dir > 0)) queue[nqueue - 1] += dir;
    else if (nqueue < MAXQ) queue[nqueue++] = dir;
}

int volume_fd(void)
{
    return fd;
}

/* 「Volume: 0.55」の数を、ロケールによらずに百分率で読む */
static bool parse(const char *s, int *pct)
{
    const char *v = strstr(s, "Volume: ");
    if (!v) return false;
    v += 8;
    if (*v < '0' || *v > '9') return false;
    long n = 0;
    while (*v >= '0' && *v <= '9' && n < 1000) n = n * 10 + (*v++ - '0');
    n *= 100;
    if (*v == '.') {
        v++;
        for (int d = 10; d >= 1; d /= 10) {
            if (*v < '0' || *v > '9') break;
            n += (*v++ - '0') * d;
        }
        if (*v >= '5' && *v <= '9') n++;  /* 3 桁目で四捨五入する */
    }
    *pct = n > 100 ? 100 : (int)n;
    return true;
}

/* wpctl の出力を読む。終わったら表示し、待っていた分を続けて実行する */
void volume_read(void)
{
    if (fd < 0) return;
    for (;;) {
        char buf[256];
        ssize_t n = read(fd, buf, sizeof buf);
        if (n > 0) {
            size_t k = (size_t)n < sizeof out - 1 - nout ? (size_t)n : sizeof out - 1 - nout;
            memcpy(out + nout, buf, k);
            nout += k;
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno == EAGAIN) return;  /* まだ続きがある */
        break;
    }
    close(fd);
    fd = -1;
    kill_at = 0;
    out[nout] = 0;
    /* 消音中は、数の後ろに「 [MUTED]」が付く */
    if (parse(out, &level)) {
        shown = SHOW_LEVEL;
        muted = strstr(out, "[MUTED]") != NULL;
    } else {
        shown = SHOW_FAILED;
        nqueue = 0;
    }
    show();
    if (nqueue) {
        int ops[MAXQ], n = nqueue;
        memcpy(ops, queue, sizeof ops);
        nqueue = 0;
        start(ops, n);
    }
}

int volume_timeout(void)
{
    long long at = hide_at && (!kill_at || hide_at < kill_at) ? hide_at : kill_at;
    if (!at) return -1;
    long long t = at - now_ms();
    return t > 0 ? (int)t : 0;
}

void volume_tick(void)
{
    long long now = now_ms();
    if (kill_at && now >= kill_at) {  /* 止めると出力が閉じ、読めなかったことになる */
        kill(-child, SIGKILL);
        kill_at = 0;
    }
    if (!hide_at || now < hide_at) return;
    hide_at = 0;
    XUnmapWindow(dpy, win);
}

void volume_raise(void)
{
    if (hide_at) XRaiseWindow(dpy, win);
}

void volume_expose(Window w)
{
    if (w && w == win && hide_at) draw();
}

void volume_tini(void)
{
    if (win) XDestroyWindow(dpy, win);
    win = None;
    hide_at = 0;
    if (fd >= 0) {
        kill(-child, SIGKILL);
        close(fd);
    }
    fd = -1;
    kill_at = 0;
    nqueue = 0;
}
