# SX-Window の画面を保存する道具

X68000 のエミュレータ [XEiJ](https://stdkmd.net/xeij/) で SX-Window を起動し、マウス操作の台本を実行して、画面を等倍の PNG で保存する。[docs/spec.md](../../docs/spec.md) の値はこの画像から測った。

SX-Window の入ったディスクと、保存した画像はリポジトリに入れない。

## 必要なもの

- XEiJ 0.26.10.08 (`XEiJ.jar`、`jSerialComm-*.jar`、`data/` のあるディレクトリ) と、それを動かす JDK
- SX-Window 3.1 が SCSI ID 0 から起動するハードディスクイメージ (`.hds`)
- Python 3 と Pillow (`runs.py` で使う)

## 使い方

```sh
./capture.sh <XEiJ のディレクトリ> <.hds> <出力先> frames.txt operations.txt dialog.txt
./runs.py <出力先>/active.png 79 57 60 22   # (79,57) から 60×22 の範囲を、色の並びで表示する
```

ディスクイメージは毎回写しを作って使うので、元のファイルは変わらない。出力先には、ディスクイメージとは別のディレクトリを指定する。JDK は `JAVA_HOME`、なければ `PATH` から探す。起動を待つ秒数は `BOOT_WAIT` (既定 45) で変えられる。起動が終わったかどうかは調べないので、`desktop.png` に起動後の画面が写っていることを確かめる。台本の実行に失敗すると 0 以外で終わる。

台本のコマンドは `CaptureAgent.java` の先頭にある。台本の座標は、測定に使ったディスクの画面に合わせてある。

同じ台本を 2 回実行すると同じ画面になる。違うのは、点滅する文字カーソルとメニューの破線だけ。
