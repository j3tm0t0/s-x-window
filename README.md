# s-x-window

「えせえっくす うぃんどう」と読む。

SHARP X68000 の GUI「SX-Window」の見た目と操作を再現する、X Window System 用のウィンドウマネージャ。Ubuntu 26.04 LTS で動かす。Wayland で動く [Wayland 版](#wayland-版)もあり、Raspberry Pi OS でも使える。開発中。

![s-x-window の画面。付属のコンソール、ファイルの一覧、文書編集、時計、電卓を開いている](docs/screenshot.png)

外観と操作の仕様は [docs/spec.md](docs/spec.md) にまとめてある。

## インストール

[Releases](https://github.com/j3tm0t0/s-x-window/releases/latest) のページから、amd64 用の deb パッケージをダウンロードし、次のコマンドでインストールする。

```sh
sudo apt install ./s-x-window_*.deb
```

リリース前の main の deb は、[GitHub Actions](https://github.com/j3tm0t0/s-x-window/actions/workflows/ci.yml) で main の実行結果を開き、成果物「deb」をダウンロードすると手に入る (GitHub へのログインが要る)。ZIP ファイルなので、展開してから上のコマンドでインストールする。

Homebrew on Linux を使っていれば、最新のリリースをビルドしてインストールできる。

```sh
brew install j3tm0t0/tap/s-x-window
```

Homebrew で入れるときは、次のことに注意する。

- ログイン画面のセッションの一覧には、入れただけでは出ない。出すには、インストールの最後に表示される `sudo install` のコマンドを実行する。`brew info s-x-window` でもう一度表示できる
- 複数の人が使うパソコンでは、一覧に出さず、deb パッケージを使う。Homebrew で入れた実行ファイルは、Homebrew を管理しているユーザーが書き換えられるため、ほかの人がログインすると、書き換えられたものがその人の権限で動くおそれがある
- 新しい版にするには、`brew update` と `brew upgrade s-x-window` を実行し、ログインし直す
- リリース前の main を使うときは、`brew install` に `--HEAD` を付ける。新しくするときは `brew upgrade --fetch-HEAD s-x-window` を実行する
- X サーバーは入らないので、`sudo apt install xserver-xorg` などで入れておく。音量の変更には `wireplumber`、ファイルを開くには `xdg-utils`、ドライブの取り出しには `udisks2` も要る
- アンインストールするときは、`/usr/share/xsessions/s-x-window.desktop` も `sudo rm` で消す

deb パッケージを自分でビルドするときは、次のコマンドを実行する。パッケージは親ディレクトリにできる。

```sh
sudo apt install build-essential debhelper pkgconf python3 libx11-dev libxext-dev libxrandr-dev libxres-dev
dpkg-buildpackage -us -uc -b
```

## 起動

- ログイン画面から: セッションの一覧で「S-X-Window」を選んでログインする。LightDM では起動を確認した。Ubuntu の標準のログイン画面 (GDM) では、まだ確認していない
- コンソールから: `sudo apt install xinit` で `startx` を入れ、次を実行する

  ```sh
  startx /etc/X11/Xsession s-x-window
  ```

- 動いているデスクトップ環境のウィンドウマネージャと入れ替える: 端末から `s-x-window -replace` を実行する。デスクトップ環境が背景を描いているときは、SX-Window の背景と左端のアイコンが隠れる。Xfce では、先に `xfdesktop --quit` を実行すると見える

どの方法でも、X.Org の X サーバー (`xserver-xorg`) が要る。Wayland で使うときは、次の [Wayland 版](#wayland-版)を使う。

終了するには、左端の SX のロゴを右クリックし、「終了」を選び、続けて開くメニューで「ログアウト」を選ぶ。同じメニューで、スリープ、パソコンの再起動、電源を切ることもできる。オプションと設定ファイルの説明は `man s-x-window` でも読める。

## Wayland 版

`s-x-window-wayland` は、枠、メニュー、操作を X 版と同じコードで動かす、Wayland のコンポジタ。[foot](https://codeberg.org/dnkl/foot) などの Wayland のアプリに、SX-Window の枠が付く。X のアプリと付属アプリは、Xwayland で動く。deb パッケージには、まだ入っていない。

[wlroots](https://gitlab.freedesktop.org/wlroots/wlroots) 0.19 が要る (Ubuntu 26.04 と、trixie の Raspberry Pi OS で、パッケージから入る)。

```sh
sudo apt install build-essential pkg-config python3 libx11-dev libxext-dev libxrandr-dev libxres-dev \
    libwlroots-0.19-dev libwayland-dev wayland-protocols libxkbcommon-dev libinput-dev libxcb-ewmh-dev libxcb-icccm4-dev \
    foot xwayland
make wayland
sudo make install-wayland        # /usr/local に、X 版と一緒に入る
# ログイン画面のセッションの一覧に出す
sudo install -D -m644 data/s-x-window-wayland.desktop /usr/share/wayland-sessions/s-x-window-wayland.desktop
```

起動する方法:

- ログイン画面のセッションの一覧で「S-X-Window (Wayland)」を選ぶ
- コンソール (Ctrl+Alt+F3 など) でログインし、`s-x-window-wayland` を実行する。入れる前に試すときは `build/s-x-window-wayland`
- ほかのデスクトップ環境の端末から実行すると、その中のウィンドウとして動く

オプションと設定ファイルは X 版と同じものを使う。本体のアイコンの右クリックで開くメニューの先頭に「端末」(foot) が加わる。foot をキーで開き、日本語も入力するには、設定ファイルに次のように書く。

```
bind Super+Return exec foot
startup fcitx5 -d
```

高精細の画面では、全体を拡大するので、アプリの文字も大きくなる。枠、メニュー、アイコン、付属アプリは拡大したまま、ほかのアプリを等倍にするには、設定ファイルに `app-scale 1` と書く。

Raspberry Pi など、スリープに対応していないパソコンでは、電源ボタンで画面をロックして消す。ロックには swaylock を使うので、入れておく (`sudo apt install swaylock`)。キーかマウスの操作でまた点くので、ログインのパスワードを入力して Enter を押すと、元の画面に戻る。

キー配列は `/etc/default/keyboard` に従う。環境変数 `XKB_DEFAULT_LAYOUT`、`XKB_DEFAULT_OPTIONS` などがあれば、そちらを使う。X 版との違いは[仕様書](docs/spec.md#wayland-版)にまとめてある。

### Raspberry Pi OS

Raspberry Pi OS (trixie、64 ビット) の例。Raspberry Pi 5 と 1920×1200 の画面で確かめた。[Releases](https://github.com/j3tm0t0/s-x-window/releases/latest) の deb は amd64 用なので、ソースからビルドする。パッケージは上の Ubuntu と同じ。日本語入力には、次も入れる。

```sh
sudo apt install fcitx5 fcitx5-mozc fonts-noto-cjk
```

上の手順で `make wayland` と `sudo make install-wayland` を実行し、セッションの一覧に出したら、`~/.config/s-x-window/config` を書く。

```
# ログインしたら日本語入力を始める
startup fcitx5 -d

# 枠やアイコンは画面に合わせて拡大し、foot やブラウザは等倍にする
app-scale 1

# Super+Enter で foot を開く
bind Super+Return exec foot

# 日本語入力の切り替えに Alt+Space を使うときは、ウィンドウのメニューの割り当てを外す
bind Alt+space none
```

パソコンを起動したときに、標準のデスクトップの代わりに開くには、自動ログインのセッションを替える。`raspi-config` で、デスクトップに自動ログインするようにしておく。

```sh
sudo cp -p /etc/lightdm/lightdm.conf /etc/lightdm/lightdm.conf.bak
sudo sed -i 's/^autologin-session=.*/autologin-session=s-x-window-wayland/' /etc/lightdm/lightdm.conf
sudo reboot
```

元に戻すには、Ctrl+Alt+F2 などでコンソールを開き、次を実行する。`raspi-config` で自動ログインの設定を変えたときも、標準のデスクトップに戻ることがある。

```sh
sudo cp -p /etc/lightdm/lightdm.conf.bak /etc/lightdm/lightdm.conf
sudo systemctl restart lightdm
```

## ビルド

```sh
sudo apt install build-essential pkg-config python3 libx11-dev libxext-dev libxrandr-dev libxres-dev
make
build/s-x-window            # X のセッションの中で起動する
```

| オプション | 意味 |
| --- | --- |
| `-scale 倍率` | 枠と文字を拡大する倍率 (1–8)。省くと、`Xft.dpi` が 96 より大きければその値から、そうでなければ画面の ppi から決める。Surface Go 2 (1920×1280、約 220 ppi) では 2 になる |
| `-config ファイル` | 設定ファイル。省くと `~/.config/s-x-window/config` を読む |
| `-replace` | 動いているウィンドウマネージャと入れ替わる |
| `-display 名前` | 接続する X サーバー |
| `-app 名前` | ウィンドウマネージャではなく、付属アプリとして動く。名前は `calc` (電卓)、`chars` (文字選択)、`clipboard` (クリップボード)、`clock` (時計)、`console` (コンソール。後ろに、実行するコマンドを書ける)、`drives` (ドライブトレイ)、`edit` (文書編集。後ろに、開くファイルを書ける)、`files` (ファイル窓。後ろに、開くフォルダを書ける)、`iconmnt` (アイコンメンテ)、`meminfo` (メモリ情報)、`panel` (コントロールパネル)、`screenstate` (画面状態の記憶)、`startscreen` (スタート画面設定)、`trash` (ごみ箱)、`about` (シェル情報) |

## 設定ファイル

`~/.config/s-x-window/config` に、設定を 1 行に 1 つずつ書く。省略した項目には既定値が使われる。`#` で始まる行は読み飛ばす。設定の変更は、SX のロゴを右クリックし、メニューから「再起動」を選ぶと反映される。誤りのある行は、行番号と理由を標準エラー出力に表示して読み飛ばす。

```
# 拡大の倍率 (1–8)。auto なら画面に合わせる
scale auto

# 色。black (線と文字)、dark、light (面)、white (明るい縁)、green (ロゴ)
color light #aab9b9

# 高さ 12 ドット以下の BDF フォント。内蔵の東雲フォントより優先して使う。複数指定できる
font ~/fonts/my12.bdf

# X68000 本体のメニュー。1 つでも指定すると、既定の項目は出さず、指定した項目だけを並べる。- は区切り線
menu apps "端末" x-terminal-emulator
menu apps -
menu apps "ブラウザ" firefox

# 背景のメニューの末尾に追加する項目
menu desktop "画面を保存" xfce4-screenshooter

# 起動したときに実行するコマンド。「再起動」では実行しない
startup nm-applet

# キーの割り当て。修飾キーは Shift、Ctrl、Alt、Super
bind Super+t exec x-terminal-emulator
bind Alt+F4 none

# 最大化したウィンドウを、オリジナルと同じく画面いっぱいに広げる (既定は yes で、左端のアイコンを避ける)
maximize-beside-icons no

# 画面の端までドラッグしても、半分に寄せたり最大化したりしない
snap-to-edges no

# 倍率をアプリに知らせない
announce-scale no

# Wayland 版で、アプリだけの倍率を決める (1–8)。既定の same なら scale と同じ
app-scale 1
```

倍率が 2 以上のときは、s-x-window がアプリに倍率を知らせるため、テーマやフォントを設定するプログラム (xfsettingsd など) を後から起動しても動かないことがある。そのときは `announce-scale no` を指定する。

`bind` に書ける操作: `next`、`prev` (ウィンドウの切り替え)、`raise-last`、`lower-first` (左端のアイコンの左右の矢印と同じ)、`close`、`maximize` (最大化の切り替え)、`fill` (最大化)、`left-half`、`right-half` (左右の半分に寄せる)、`restore` (元の大きさに戻す)、`fullscreen`、`move`、`resize`、`window-menu`、`system-menu`、`apps-menu`、`desktop-menu`、`volume-up`、`volume-down`、`volume-mute` (音量)、`suspend` (スリープ)、`arrange` (デスクトップの整頓)、`tile` (並べて表示)、`hide` (隠す)、`show-last` (最後に隠したものを出す)、`prev-screen`、`next-screen` (画面の切り替え)、`move-to-prev-screen`、`move-to-next-screen` (アクティブなウィンドウも一緒に移す)、`exec コマンド`、`none`。既定の割り当ては[仕様書](docs/spec.md#キーボード)にある。

## 試験

Xvfb の中で動かし、枠の絵柄を仕様書の表と 1 ドット単位で比べ、操作の結果を確かめる。

```sh
sudo apt install xvfb python3-xlib python3-pil xterm x11-apps x11-xserver-utils locales
make check
```

Wayland 版は、画面のない状態で動かして、foot の操作、キー入力、Xwayland、画面のロックなどを確かめる。

```sh
sudo apt install foot xwayland grim wl-clipboard swaylock wlopm python3-pil fonts-liberation
make check-wayland
```

## 権利

`fonts/` の東雲フォントと `wayland/protocol/` を除き、MIT ライセンス ([LICENSE](LICENSE)) で公開する。

シャープのプログラム、ROM、フォント、アイコン画像は含まない。

`fonts/` の東雲フォントはパブリックドメイン ([LICENSE.shinonome](fonts/LICENSE.shinonome))。

`wayland/protocol/` の XML は wlroots などのもので、ライセンスは各ファイルの中にある。
