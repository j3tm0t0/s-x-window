/* 電源ボタン。s-x-window が動いている間は、logind に電源ボタンを処理させず、押されたらスリープする */
#define _GNU_SOURCE
#include "sxw.h"
#include <signal.h>
#include <stdlib.h>
#include <fcntl.h>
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

/* 電源ボタンが押された */
void power_key(void)
{
    static long long last = -1000000;
    /* 止められていなければ logind が処理するので、重ねてスリープしない */
    if (!inhibitor) return;
    /* 電源ボタンで復帰すると、復帰させた押下が届くことがある。CLOCK_MONOTONIC はスリープ中に進まないので、
       スリープの指示から 2 秒以内の押下は、復帰させた押下とみなして捨てる */
    long long now = now_ms();
    if (now - last < 2000) return;
    last = now;
    spawn("exec systemctl suspend");
}

void power_tini(void)
{
    if (keep >= 0) close(keep);
    keep = -1;
    inhibitor = 0;
}
