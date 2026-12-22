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
static int keep = -1;  /* これが閉じると、止めていた分が戻る */

/* XF86PowerOff に操作が割り当ててあれば、logind の電源ボタンの処理を止める */
void power_init(void)
{
    if (inhibitor || !keys_handles_power()) return;
    /* s-x-window が異常終了したときも止めたままにならないように、cat の標準入力をパイプにする。
       s-x-window が終わると書く側が閉じ、cat と systemd-inhibit が終わる */
    int fd[2];
    if (pipe2(fd, O_CLOEXEC) < 0) return;
    pid_t p = fork();
    if (p < 0) {
        close(fd[0]);
        close(fd[1]);
        return;
    }
    if (!p) {
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, NULL);
        setsid();
        dup2(fd[0], 0);
        execlp("systemd-inhibit", "systemd-inhibit", "--what=handle-power-key", "--who=s-x-window",
               "--why=s-x-window handles the power button", "--mode=block", "cat", (char *)NULL);
        _exit(127);
    }
    close(fd[0]);
    keep = fd[1];
    inhibitor = p;
}

/* 止めているプロセスが終わったら、logind の処理に戻っている */
void power_reaped(pid_t pid, int status)
{
    if (!inhibitor || pid != inhibitor) return;
    if (keep >= 0) close(keep);
    keep = -1;
    inhibitor = 0;
    /* 127 は systemd-inhibit がない (systemd のない環境)。そのときは logind もないので黙る */
    if (!(WIFEXITED(status) && WEXITSTATUS(status) == 127))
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
    asked = clock_ms(CLOCK_MONOTONIC);
    asked_gap = clock_ms(CLOCK_BOOTTIME) - asked;
    spawn("exec systemctl suspend");
}

/* 押されたキーで、スリープする。button は修飾なしの電源ボタン */
void power_key(bool button)
{
    /* 電源ボタンを止められていなければ logind が処理するので、重ねてスリープしない */
    if (button && !inhibitor) return;
    if (asked >= 0) {
        long long now = clock_ms(CLOCK_MONOTONIC);
        /* CLOCK_MONOTONIC はスリープ中に進まず、CLOCK_BOOTTIME は進む。差が増えていれば、指示の後にスリープした */
        bool slept = clock_ms(CLOCK_BOOTTIME) - now - asked_gap > 1000;
        /* 電源ボタンで復帰すると、復帰させた押下が届くことがある。スリープした後の最初の押下は、指示からの
           CLOCK_MONOTONIC の経過 (スリープに入るまでと、復帰してからの時間) が 10 秒未満なら捨てる。
           スリープに入る前に続けて押したときも、2 秒未満なら捨てる */
        if (now - asked < (slept ? 10000 : 2000)) {
            if (slept) asked = -1;
            return;
        }
    }
    power_suspend();
}

void power_tini(void)
{
    if (keep >= 0) close(keep);
    keep = -1;
    inhibitor = 0;
}
