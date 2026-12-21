#!/bin/bash
# 何も入っていない Ubuntu 26.04 に deb を入れ、startx と LightDM のそれぞれから X のセッションとして起動できるか確かめる。
# コンテナの中で root で実行する。画面がないので、X サーバーには Xvfb を使う。
#   docker run --rm -v "$PWD":/w -w /w ubuntu:26.04 sh -c 'apt-get update -qq; tests/session.sh dist/*.deb'
set -eu
deb=$(realpath "$1")
export DEBIAN_FRONTEND=noninteractive

apt-get install -y -qq --no-install-recommends "$deb" >/dev/null
test "$(readlink -f /usr/bin/x-window-manager)" = /usr/bin/s-x-window
s-x-window -version
apt-get install -y -qq --no-install-recommends xvfb xinit x11-common x11-xserver-utils x11-utils xterm lightdm \
    lightdm-gtk-greeter dbus dbus-x11 procps >/dev/null
useradd -m -s /bin/bash tester

# LightDM は X.Org 用の引数 (vt7 など) を付けて起動するので、Xvfb が知っているものだけを渡す
cat > /usr/local/bin/xvfb-server <<'S'
#!/bin/bash
args=()
while [ $# -gt 0 ]; do
    case $1 in
    :*) args+=("$1") ;;
    -auth) args+=("$1" "$2"); shift ;;
    esac
    shift
done
exec Xvfb "${args[@]}" -screen 0 1920x1280x24
S
chmod +x /usr/local/bin/xvfb-server

# $1 の画面で s-x-window が動き、アプリのウィンドウを管理するまで待つ
check() {
    for _ in $(seq 60); do
        if su tester -c "DISPLAY=$1 xprop -root _NET_SUPPORTING_WM_CHECK" 2>/dev/null | grep -q 0x; then
            id=$(su tester -c "DISPLAY=$1 xprop -root _NET_SUPPORTING_WM_CHECK" | sed 's/.*# //')
            su tester -c "DISPLAY=$1 xprop -id $id _NET_WM_NAME" | grep -i s-x-window || return 1  # || の左で呼ぶと set -e は無効になる
            su tester -c "DISPLAY=$1 timeout 20 xterm -e sleep 15" &
            for _ in $(seq 30); do
                su tester -c "DISPLAY=$1 xprop -root _NET_CLIENT_LIST" | grep -q 0x && return 0
                sleep 0.5
            done
            return 1
        fi
        sleep 1
    done
    return 1
}

echo "== startx"
su - tester -c 'startx /etc/X11/Xsession s-x-window -- /usr/bin/Xvfb :5 -screen 0 1920x1280x24' > /tmp/startx.log 2>&1 &
check :5 || { cat /tmp/startx.log ~tester/.xsession-errors; exit 1; }
pkill -TERM -x s-x-window
for _ in $(seq 20); do pgrep -x Xvfb >/dev/null || break; sleep 0.5; done
if pgrep -x Xvfb; then echo "s-x-window が終わっても、セッションが終わらない"; exit 1; fi

echo "== LightDM"
mkdir -p /etc/lightdm/lightdm.conf.d /run/dbus
cat > /etc/lightdm/lightdm.conf.d/90-test.conf <<'S'
[Seat:*]
xserver-command=/usr/local/bin/xvfb-server
autologin-user=tester
autologin-session=s-x-window
S
dbus-daemon --system --fork
lightdm > /tmp/lightdm.log 2>&1 &
check :0 || { cat /tmp/lightdm.log /var/log/lightdm/*.log ~tester/.xsession-errors; exit 1; }
echo "セッションの確認: 成功"
