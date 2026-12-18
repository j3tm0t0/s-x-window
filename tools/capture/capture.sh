#!/usr/bin/env bash
# SX-Window を XEiJ で起動し、操作の台本を実行して画面を保存する。
# 使い方: capture.sh <XEiJ のディレクトリ> <SX-Window の入った .hds> <出力先> <台本>...
# HDS は毎回写しを作って使うので、元のファイルは変わらない。
set -euo pipefail
[ $# -ge 4 ] || { sed -n 2,4p "$0"; exit 2; }
unset CDPATH
abs() { local d; d=$(cd -P "$(dirname "$1")" && pwd -P) || return 1; echo "$d/$(basename "$1")"; }
here=$(cd -P "$(dirname "$0")" && pwd -P)
xeij=$(abs "$1"); hds=$(abs "$2"); mkdir -p "$3"; out=$(abs "$3"); shift 3
# シンボリックリンクなら実体をたどる
hds=$(realpath "$hds")
# 出力する画像が元のディスクイメージを上書きしないように、同じディレクトリへの出力は断る
[ ! "$out" -ef "$(dirname "$hds")" ] || { echo "出力先は、ディスクイメージとは別のディレクトリにする" >&2; exit 2; }
scripts=(); for s in "$@"; do p=$(abs "$s"); scripts+=("$p"); done
[ -z "${JAVA_HOME:-}" ] || PATH=$JAVA_HOME/bin:$PATH
javac -version >/dev/null 2>&1 || { echo "JDK が見つからない。JAVA_HOME を設定する" >&2; exit 1; }
work=$(mktemp -d "${TMPDIR:-/tmp}/sxcap.XXXXXX"); work=$(cd "$work" && pwd); pid=
# 移動先がディレクトリへのシンボリックリンクでも、その中に入れずに置き換える
move() { [ -L "$2" ] || [ ! -d "$2" ] || return 1; if mv --version >/dev/null 2>&1; then mv -fT "$1" "$2"; else mv -fh "$1" "$2"; fi; }
cleanup() {
  if [ -n "$pid" ]; then kill "$pid" 2>/dev/null || true; wait "$pid" 2>/dev/null || true; fi
  if [ -e "$work/log.txt" ] && ! move "$work/log.txt" "$out/log.txt"; then
    rm -f "$work/sx.hds"
    echo "ログを出力先に保存できない。$work/log.txt に残した" >&2
    exit 1
  fi
  rm -rf "$work"
}
trap cleanup EXIT
mkdir "$work/home" "$work/tmp" "$work/cls"
javac -d "$work/cls" "$here/CaptureAgent.java"
echo 'Premain-Class: CaptureAgent' > "$work/mf"
jar cfm "$work/agent.jar" "$work/mf" -C "$work/cls" .
cp "$xeij"/XEiJ.jar "$xeij"/jSerialComm-*.jar "$work/"; cp -r "$xeij/data" "$work/data"
cp "$hds" "$work/sx.hds"
# ログは作業ディレクトリに書き、終わるときに出力先へ移す。出力先の log.txt がシンボリックリンクでも、その先には書かない
cd "$work"
java -javaagent:agent.jar="$work/cmd"$'\n'"$out" -Duser.home="$work/home" -Djava.io.tmpdir="$work/tmp" \
  -jar XEiJ.jar -boot=sc0 -si0="$work/sx.hds" -flrinformed=on -usecanvas=off \
  -saveonexit=off -sound=off > "$work/log.txt" 2>&1 & pid=$!
sleep "${BOOT_WAIT:-45}"
for s in "${scripts[@]}"; do
  cp "$s" "$work/cmd.t"; mv "$work/cmd.t" "$work/cmd"
  t=$SECONDS
  while [ -e "$work/cmd" ]; do
    [ $((SECONDS - t)) -lt "${SCRIPT_TIMEOUT:-300}" ] || { echo "$s が終わらない。$out/log.txt を参照" >&2; exit 1; }
    kill -0 "$pid" || { echo "XEiJ が終了した。$out/log.txt を参照" >&2; exit 1; }
    sleep 0.2
  done
  rm "$work/cmd.ok" 2>/dev/null || { echo "$s の実行に失敗した。$out/log.txt を参照" >&2; exit 1; }
done
