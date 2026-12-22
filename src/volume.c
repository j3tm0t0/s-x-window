/* 音量キーの処理と、音量の表示。音量は wpctl で変え、終わるのを待たずにイベントの処理を続ける。
   終わったことは SIGCHLD で知る */
#define _GNU_SOURCE
#include "sxw.h"
#include <X11/extensions/shape.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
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
#define WAIT_MS 5000 /* wpctl 1 回がこれより長くかかったら止める */

/* 音量を変える手順の 1 段。wpctl を 1 回ずつ実行する */
typedef enum { RUN_ID, RUN_MUTE, RUN_UNMUTE, RUN_UP, RUN_DOWN, RUN_GET } Run;
typedef struct { Run run; int pct; } Stage;

static int *ops;                 /* 実行中に押された操作。終わってから押された順に実行する */
static int nops, capops;         /* op は正なら上げる回数、負なら下げる回数、0 なら消音の切り替え */
static Stage *stages;            /* 実行中の手順 */
static int nstages, stage;
static pid_t child;              /* 実行中の wpctl */
static int outfd = -1;           /* get-volume の出力 */
static long long kill_at;
static char out[256];
static size_t nout;
static char sink[16];             /* 手順の間に既定の出力が替わっても、最初に調べた出力だけを変える */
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

static void failed(void)
{
    shown = SHOW_FAILED;
    nops = 0;
    free(stages);
    stages = NULL;
    nstages = 0;
    show();
}

static void run_stage(void)
{
    char pct[16];
    const Stage *st = &stages[stage];
    snprintf(pct, sizeof pct, "%d%%%c", st->pct, st->run == RUN_UP ? '+' : '-');
    const char *argv[8] = {"wpctl"};
    switch (st->run) {
    case RUN_ID: argv[1] = "inspect", argv[2] = "@DEFAULT_AUDIO_SINK@"; break;
    case RUN_MUTE: argv[1] = "set-mute", argv[2] = sink, argv[3] = "toggle"; break;
    case RUN_UNMUTE: argv[1] = "set-mute", argv[2] = sink, argv[3] = "0"; break;
    case RUN_UP: argv[1] = "set-volume", argv[2] = "-l", argv[3] = "1.0", argv[4] = sink, argv[5] = pct; break;
    case RUN_DOWN: argv[1] = "set-volume", argv[2] = sink, argv[3] = pct; break;
    case RUN_GET: argv[1] = "get-volume", argv[2] = sink; break;
    }
    int p[2] = {-1, -1};
    if ((st->run == RUN_GET || st->run == RUN_ID) && pipe2(p, O_CLOEXEC) < 0) {
        failed();
        return;
    }
    pid_t pid = fork();
    if (pid < 0) {
        if (p[0] >= 0) close(p[0]), close(p[1]);
        failed();
        return;
    }
    if (!pid) {
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, NULL);
        int null = open("/dev/null", O_RDWR);
        if (null >= 0) dup2(null, 0), dup2(null, 1), dup2(null, 2);
        if (p[1] >= 0) dup2(p[1], 1);
        setenv("LC_ALL", "C", 1);
        execvp("wpctl", (char *const *)argv);
        _exit(127);
    }
    if (p[1] >= 0) {
        close(p[1]);
        fcntl(p[0], F_SETFL, O_NONBLOCK);
    }
    outfd = p[0];
    nout = 0;
    child = pid;
    kill_at = now_ms() + WAIT_MS;
}

/* 待っていた操作を手順に直して、実行を始める */
static void begin(void)
{
    stages = malloc((2 * nops + 2) * sizeof *stages);
    if (!stages) {
        failed();
        return;
    }
    nstages = 0;
    stages[nstages++] = (Stage){RUN_ID, 0};
    for (int i = 0; i < nops; i++) {
        if (!ops[i]) stages[nstages++] = (Stage){RUN_MUTE, 0};
        else if (ops[i] > 0) {  /* 上げるときは消音を解く。100% より上げてあっても大きな音が出ないよう、先に抑える */
            stages[nstages++] = (Stage){RUN_UP, ops[i] * STEP};
            stages[nstages++] = (Stage){RUN_UNMUTE, 0};
        } else {
            stages[nstages++] = (Stage){RUN_DOWN, -ops[i] * STEP};
        }
    }
    stages[nstages++] = (Stage){RUN_GET, 0};
    nops = 0;
    stage = 0;
    run_stage();
}

void volume_change(int dir)
{
    /* 同じ向きが続いたら 1 つにまとめる */
    if (dir && nops && ops[nops - 1] && (ops[nops - 1] > 0) == (dir > 0)) {
        ops[nops - 1] += dir;
    } else {
        if (nops == capops) {
            int n = capops ? capops * 2 : 8;
            int *p = realloc(ops, n * sizeof *p);
            if (!p) return;
            ops = p;
            capops = n;
        }
        ops[nops++] = dir;
    }
    if (!child) begin();  /* 実行中なら、終わってから続けて実行する */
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

/* 終わった子が実行中の wpctl なら、結果を見て次の段に進む */
void volume_reaped(pid_t pid, int status)
{
    if (!child || pid != child) return;
    child = 0;
    kill_at = 0;
    bool ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
    if (outfd >= 0) {  /* 子は終わっているので、残りはすべてパイプにある */
        char buf[256];
        for (;;) {
            ssize_t n = read(outfd, buf, sizeof buf);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            size_t k = (size_t)n < sizeof out - 1 - nout ? (size_t)n : sizeof out - 1 - nout;
            memcpy(out + nout, buf, k);
            nout += k;
        }
        close(outfd);
        outfd = -1;
    }
    out[nout] = 0;
    /* inspect の出力の 1 行目は「id 52, type PipeWire:Interface:Node」 */
    unsigned long id;
    if (ok && stages[stage].run == RUN_ID)
        ok = sscanf(out, "id %lu,", &id) == 1 && snprintf(sink, sizeof sink, "%lu", id) < (int)sizeof sink;
    if (!ok) {
        failed();
        return;
    }
    if (++stage < nstages) {
        run_stage();
        return;
    }
    free(stages);
    stages = NULL;
    nstages = 0;
    /* 消音中は、数の後ろに「 [MUTED]」が付く */
    if (!parse(out, &level)) {
        failed();
        return;
    }
    shown = SHOW_LEVEL;
    muted = strstr(out, "[MUTED]") != NULL;
    show();
    if (nops) begin();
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
    if (kill_at && now >= kill_at) {  /* 止めると、終わったときに失敗したことになる */
        kill(child, SIGKILL);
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

void volume_raise_over(Window w)
{
    if (w != win) volume_raise();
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
    if (child) kill(child, SIGKILL);
    child = 0;
    if (outfd >= 0) close(outfd);
    outfd = -1;
    kill_at = 0;
    nops = 0;
    free(stages);
    stages = NULL;
    free(ops);
    ops = NULL;
    capops = 0;
}
