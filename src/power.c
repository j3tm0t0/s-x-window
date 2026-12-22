/* 電源ボタン。s-x-window が動いている間は、logind に電源ボタンを処理させず、押されたらスリープする */
#define _GNU_SOURCE
#include "sxw.h"
#include <signal.h>
#include <stdlib.h>
#include <fcntl.h>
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

void power_tini(void)
{
    if (keep >= 0) close(keep);
    keep = -1;
    inhibitor = 0;
}
