/* 電源ボタン。s-x-window が動いている間は、logind に電源ボタンを処理させず、押されたらスリープする */
#define _GNU_SOURCE
#include "sxw.h"
#include <signal.h>
#include <stdlib.h>
#include <fcntl.h>
#include <time.h>
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>

static pid_t inhibitor;
static int keep = -1;    /* これが閉じると、止めていた分が戻る */
static int ready = -1;   /* logind が止めるのを認めると、1 行届く */
static bool given_up;    /* 止められなかった。何度も試さない */
static bool no_systemd;  /* systemd-inhibit がない。logind もないので、電源ボタンをほかのキーと同じに扱う */

static void stop(void)
{
    if (keep >= 0) close(keep);
    if (ready >= 0) close(ready);
    keep = ready = -1;
    inhibitor = 0;
}

/* 電源ボタンを受け取れるなら、logind の電源ボタンの処理を止める。受け取れなくなったら戻す */
void power_update(void)
{
    if (!keys_handles_power()) {
        stop();
        return;
    }
    if (inhibitor || given_up) return;
    /* s-x-window が異常終了したときも止めたままにならないように、cat の標準入力をパイプにする。
       s-x-window が終わると書く側が閉じ、cat と systemd-inhibit が終わる */
    int in[2], out[2];
    if (pipe2(in, O_CLOEXEC) < 0) {
        perror("s-x-window: 電源ボタンを logind から引き取れなかった");
        return;
    }
    if (pipe2(out, O_CLOEXEC | O_NONBLOCK) < 0) {
        perror("s-x-window: 電源ボタンを logind から引き取れなかった");
        close(in[0]);
        close(in[1]);
        return;
    }
    pid_t p = fork();
    if (p < 0) {
        perror("s-x-window: 電源ボタンを logind から引き取れなかった");
        close(in[0]);
        close(in[1]);
        close(out[0]);
        close(out[1]);
        return;
    }
    if (!p) {
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, NULL);
        setsid();
        dup2(in[0], 0);
        dup2(out[1], 1);
        fcntl(1, F_SETFL, 0);
        /* systemd-inhibit は、logind が認めてから後ろのコマンドを動かす */
        execlp("systemd-inhibit", "systemd-inhibit", "--what=handle-power-key", "--who=s-x-window",
               "--why=s-x-window handles the power button", "--mode=block", "sh", "-c", "echo; exec cat", (char *)NULL);
        _exit(127);
    }
    close(in[0]);
    close(out[1]);
    keep = in[1];
    ready = out[0];
    inhibitor = p;
}

/* logind が止めるのを認めたか */
bool power_inhibited(void)
{
    if (!inhibitor) return false;
    if (ready < 0) return true;
    char c;
    if (read(ready, &c, 1) != 1) return false;
    close(ready);
    ready = -1;
    return true;
}

/* 電源ボタンを logind に任せるので、s-x-window では何もしない */
bool power_defers(void)
{
    return !no_systemd && !power_inhibited();
}

/* 止めているプロセスが終わったら、logind の処理に戻っている */
void power_reaped(pid_t pid, int status)
{
    if (!inhibitor || pid != inhibitor) return;
    stop();
    given_up = true;
    /* systemd-inhibit を動かせず (127)、systemd も動いていなければ、logind もないので黙る。
       systemd が動いていれば、systemd-inhibit を動かせなかっただけなので、電源ボタンは logind に任せる */
    no_systemd = WIFEXITED(status) && WEXITSTATUS(status) == 127 && access("/run/systemd/system", F_OK) != 0;
    if (!no_systemd)
        fprintf(stderr, "s-x-window: 電源ボタンを logind から引き取れなかった。電源ボタンは logind が処理する\n");
}

static long long clock_ms(clockid_t id)
{
    struct timespec t;
    clock_gettime(id, &t);
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

static long long asked = -1;  /* スリープを指示した時刻 (CLOCK_MONOTONIC)。-1 なら指示していない */
static long long asked_gap;   /* そのときの CLOCK_BOOTTIME と CLOCK_MONOTONIC の差 */

void power_suspend(void)
{
    /* 画面ロックのプログラムがスリープの前に入力をグラブできるよう、メニューとドラッグをやめてグラブを放す */
    keys_end_switch();
    menu_close();
    drag_cancel();
    /* キーのグラブは、押したキーを離すまで続く。離す前にスリープに入ることがあるので放す */
    XUngrabKeyboard(dpy, CurrentTime);
    XUngrabPointer(dpy, CurrentTime);  /* 枠でボタンを押したままのドラッグは、ボタンを押したときの自動のグラブ */
    hold_cancel();
    XSync(dpy, False);
    asked = clock_ms(CLOCK_MONOTONIC);
    asked_gap = clock_ms(CLOCK_BOOTTIME) - asked;
    spawn("exec systemctl suspend");
}

/* 電源ボタンの押下を、スリープの指示の直後か復帰させた押下として捨てるなら真 */
bool power_wake_press(void)
{
    if (asked >= 0) {
        long long now = clock_ms(CLOCK_MONOTONIC);
        /* CLOCK_MONOTONIC はスリープ中に進まず、CLOCK_BOOTTIME は進む。差が増えていれば、指示の後にスリープした */
        bool slept = clock_ms(CLOCK_BOOTTIME) - now - asked_gap > 100;  /* 読み取りのずれは 1 ミリ秒もない */
        /* 電源ボタンで復帰すると、復帰させた押下が届くことがある。スリープした後の最初の押下は、指示からの
           CLOCK_MONOTONIC の経過 (スリープに入るまでと、復帰してからの時間) が 10 秒未満なら捨てる。
           スリープに入る前に続けて押したときも、2 秒未満なら捨てる */
        if (now - asked < (slept ? 10000 : 2000)) {
            if (slept) asked = -1;
            return true;
        }
    }
    return false;
}

void power_tini(void)
{
    stop();
}
