# s-x-window

「えせえっくす うぃんどう」と読む。

SHARP X68000 の GUI「SX-Window」の見た目と操作を再現する、X Window System 用のウィンドウマネージャ。Ubuntu 26.04 LTS で動かす。開発中。

外観と操作の仕様は [docs/spec.md](docs/spec.md) にまとめてある。

## ビルド

```sh
sudo apt install build-essential pkg-config python3 libx11-dev libxext-dev libxrandr-dev
make
build/s-x-window            # X のセッションの中で起動する
```

| オプション | 意味 |
| --- | --- |
| `-scale 倍率` | 枠と文字を拡大する倍率 (1–8)。省くと、`Xft.dpi` が 96 より大きければその値から、そうでなければ画面の ppi から決める。Surface Go 2 (1920×1280、約 220 ppi) では 2 になる |
| `-replace` | 動いているウィンドウマネージャと入れ替わる |
| `-display 名前` | 接続する X サーバー |

## 試験

Xvfb の中で動かし、枠の絵柄を仕様書の表と 1 ドット単位で比べ、操作の結果を確かめる。

```sh
sudo apt install xvfb python3-xlib python3-pil xterm x11-apps x11-xserver-utils
make check
```

## 権利

シャープのプログラム、ROM、フォント、アイコン画像は含まない。

`fonts/` の東雲フォントはパブリックドメイン ([LICENSE.shinonome](fonts/LICENSE.shinonome))。
