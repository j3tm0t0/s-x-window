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
static int fd = -1;              /* 実行中の wpctl の出力 */
static char out[256];
static size_t nout;
static int pending_steps;        /* 実行中に押された分。終わってからまとめて変える */
static bool pending_mute;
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

static void start(int steps, bool mute)
{
    char cmd[256];
    const char *sink = "@DEFAULT_AUDIO_SINK@";
    if (mute)
        snprintf(cmd, sizeof cmd, "wpctl set-mute %s toggle && wpctl get-volume %s", sink, sink);
    else if (steps > 0)  /* 上げるときは消音を解く */
        snprintf(cmd, sizeof cmd, "wpctl set-mute %s 0 && wpctl set-volume -l 1.0 %s %d%%+ && wpctl get-volume %s",
                 sink, sink, steps * STEP, sink);
    else
        snprintf(cmd, sizeof cmd, "wpctl set-volume %s %d%%- && wpctl get-volume %s", sink, -steps * STEP, sink);
    int p[2];
    if (pipe2(p, O_CLOEXEC) < 0) return;
    pid_t pid = fork();
    if (pid < 0) {
        close(p[0]);
        close(p[1]);
        return;
    }
    if (!pid) {
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, NULL);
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
    nout = 0;
}

void volume_change(int dir)
{
    if (fd >= 0) {  /* 順番が入れ替わらないように、前の分が終わるのを待つ */
        if (dir) pending_steps += dir;
        else pending_mute = !pending_mute;
        return;
    }
    start(dir, !dir);
}

int volume_fd(void)
{
    return fd;
}

/* wpctl の出力を読む。終わったら表示し、待っていた分を続けて変える */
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
    out[nout] = 0;
    /* 出力は「Volume: 0.50」。消音中は後ろに「 [MUTED]」が付く */
    char *v = strstr(out, "Volume: ");
    double f;
    if (v && sscanf(v + 8, "%lf", &f) == 1) {
        shown = SHOW_LEVEL;
        level = f < 0 ? 0 : f > 1 ? 100 : (int)(f * 100 + 0.5);
        muted = strstr(v, "[MUTED]") != NULL;
    } else {
        shown = SHOW_FAILED;
        pending_steps = 0;
        pending_mute = false;
    }
    show();
    if (pending_mute) {
        pending_mute = false;
        start(0, true);
    } else if (pending_steps) {
        int s = pending_steps;
        pending_steps = 0;
        start(s, false);
    }
}

int volume_timeout(void)
{
    if (!hide_at) return -1;
    long long t = hide_at - now_ms();
    return t > 0 ? (int)t : 0;
}

void volume_tick(void)
{
    if (!hide_at || now_ms() < hide_at) return;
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
    if (fd >= 0) close(fd);
    fd = -1;
}
