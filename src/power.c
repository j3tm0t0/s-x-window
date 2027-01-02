/* 電源ボタン。s-x-window が動いている間は、logind に電源ボタンを処理させず、押されたらスリープする。
   スリープできないパソコンでは、画面をロックして消す */
#define _GNU_SOURCE
#include "sxw.h"
#include <signal.h>
#include <stdlib.h>
#include <fcntl.h>
#include <time.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static pid_t inhibitor;
static int keep = -1;    /* これが閉じると、止めていた分が戻る */
static int ready = -1;   /* logind が止めるのを認めると、1 行届く */
static bool given_up;    /* 止められなかった。何度も試さない */
static bool agreed;      /* logind が止めるのを認めた */
static Time since;       /* 認めたと分かったときの X サーバーの時刻 */
static long long since_ms;  /* そのときの CLOCK_MONOTONIC */
static bool no_systemd;  /* systemd が動いていない。logind もないので、電源ボタンをほかのキーと同じに扱う */

static void stop(void)
{
    if (keep >= 0) close(keep);
    if (ready >= 0) close(ready);
    keep = ready = -1;
    inhibitor = 0;
    agreed = false;
}

/* 電源ボタンを受け取れるなら、logind の電源ボタンの処理を止める。受け取れなくなったら戻す */
bool power_systemd(void)
{
    return access("/run/systemd/system", F_OK) == 0;
}

void power_update(void)
{
    no_systemd = !power_systemd();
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
        given_up = true;
        return;
    }
    if (pipe2(out, O_CLOEXEC | O_NONBLOCK) < 0) {
        perror("s-x-window: 電源ボタンを logind から引き取れなかった");
        given_up = true;
        close(in[0]);
        close(in[1]);
        return;
    }
    pid_t p = fork();
    if (p < 0) {
        perror("s-x-window: 電源ボタンを logind から引き取れなかった");
        given_up = true;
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
        /* 0 か 1 が空いていて pipe2 がその番号を返すと、dup2 は何もせず O_CLOEXEC が残る */
        fcntl(0, F_SETFD, 0);
        fcntl(1, F_SETFD, 0);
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

/* poll で見るファイル記述子。logind が止めるのを認めると読める。なければ -1 */
int power_fd(void)
{
    return ready;
}

void power_tick(void)
{
    char c;
    if (ready < 0) return;
    ssize_t n = read(ready, &c, 1);
    if (n < 0) return;  /* まだ届いていない */
    /* 1 行届いたら認めた。届かずに閉じたら (n == 0) 認めていない。どちらも以後は見ない */
    close(ready);
    ready = -1;
    if (n == 1) {
        agreed = true;
        since = server_time();
        since_ms = now_ms();
    }
}

/* time に押された電源ボタンのときに、logind の処理を止めていたか。認める前に押されてキューに残っていた
   押下は、logind が処理している */
bool power_inhibited(Time time)
{
    if (!inhibitor || !agreed) return false;
    /* SIGCHLD を処理する前に systemd-inhibit が終わっていれば、logind の処理に戻っている */
    int status;
    pid_t p = inhibitor;
    if (waitpid(p, &status, WNOHANG) == p) {
        power_reaped(p, status);
        return false;
    }
    /* 認める前の押下がキューに残っていても、すぐに処理される。X の時刻は 32 ビットで一周するので、
       比べるのは認めてから 10 秒の間だけにする */
    if (now_ms() - since_ms < 10000 && (int32_t)(uint32_t)(time - since) < 0) return false;
    return true;
}

/* 電源ボタンを logind に任せるので、s-x-window では何もしない */
bool power_defers(Time time)
{
    /* systemd-inhibit が動いている間は、認めるまで logind に任せる。動いていなければ、logind があれば任せる */
    if (inhibitor) return !power_inhibited(time);
    return !no_systemd;
}

/* 止めているプロセスが終わったら、logind の処理に戻っている */
void power_reaped(pid_t pid, int status)
{
    (void)status;
    if (!inhibitor || pid != inhibitor) return;
    stop();
    given_up = true;
    /* systemd が動いていなければ (power_update で調べてある)、logind もないので黙る。電源ボタンはほかのキーと
       同じに扱う。systemd が動いていれば、止められなかっただけなので、電源ボタンは logind に任せる */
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

/* カーネルがスリープに対応しているか。Raspberry Pi などは対応していない。logind も同じファイルを見て決める */
bool power_can_suspend(void)
{
    const char *path = getenv("SXW_POWER_STATE");  /* 試験で使う */
    char s[128] = "";
    FILE *f = fopen(path ? path : "/sys/power/state", "re");
    if (!f) return false;
    if (!fgets(s, sizeof s, f)) *s = 0;
    fclose(f);
    return strstr(s, "mem") || strstr(s, "standby") || strstr(s, "freeze");
}

void power_suspend(void)
{
    /* 押し続けたキーで、続けて指示しない。グラブを放すので、オートリピートを離したことが届かず、
       リピートと見分けられないことがある */
    if (asked >= 0) {
        long long now = clock_ms(CLOCK_MONOTONIC);
        if (clock_ms(CLOCK_BOOTTIME) - now - asked_gap <= 100 && now - asked < 2000) return;
    }
    /* 画面ロックのプログラムがスリープの前に入力をグラブできるよう、メニューとドラッグをやめてグラブを放す */
    keys_end_switch();
    menu_close();
    drag_cancel();
    /* キーのグラブは、押したキーを離すまで続く。離す前にスリープに入ることがあるので放す */
    XUngrabKeyboard(dpy, CurrentTime);
    XUngrabPointer(dpy, CurrentTime);  /* 枠でボタンを押したままのドラッグは、ボタンを押したときの自動のグラブ */
    hold_cancel();
    XSync(dpy, False);
    const bool can = power_can_suspend();
#ifdef SXW_WAYLAND
    if (!can) {
        wayland_blank();
        return;
    }
#endif
    asked = clock_ms(CLOCK_MONOTONIC);
    asked_gap = clock_ms(CLOCK_BOOTTIME) - asked;
    /* 消してすぐにボタンを離すと、また点くので、少し待つ */
    spawn(can ? "exec systemctl suspend" : "loginctl lock-session; sleep 1; exec xset dpms force off");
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
