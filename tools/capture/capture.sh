#!/usr/bin/env bash
# SX-Window を XEiJ で起動し、操作の台本を実行して画面を保存する。
# 使い方: capture.sh <XEiJ のディレクトリ> <SX-Window の入った .hds> <出力先> <台本>...
# HDS は毎回写しを作って使うので、元のファイルは変わらない。
set -euo pipefail
[ $# -ge 4 ] || { sed -n 2,4p "$0"; exit 2; }
abs() { echo "$(cd "$(dirname "$1")" && pwd)/$(basename "$1")"; }
here=$(cd "$(dirname "$0")" && pwd)
xeij=$(abs "$1"); hds=$(abs "$2"); mkdir -p "$3"; out=$(abs "$3"); shift 3
scripts=(); for s in "$@"; do scripts+=("$(abs "$s")"); done
JAVA_HOME=${JAVA_HOME:-/opt/homebrew/opt/openjdk}; java=$JAVA_HOME/bin
work=$(mktemp -d "${TMPDIR:-/tmp}/sxcap.XXXXXX"); pid=
trap '[ -z "$pid" ] || kill "$pid" 2>/dev/null || true; rm -rf "$work"' EXIT
mkdir "$work/home" "$work/tmp" "$work/cls"
"$java/javac" -d "$work/cls" "$here/CaptureAgent.java"
echo 'Premain-Class: CaptureAgent' > "$work/mf"
"$java/jar" cfm "$work/agent.jar" "$work/mf" -C "$work/cls" .
cp "$xeij"/XEiJ.jar "$xeij"/jSerialComm-*.jar "$work/"; cp -r "$xeij/data" "$work/data"
cp "$hds" "$work/sx.hds"
cd "$work"
"$java/java" -javaagent:agent.jar="$work/cmd" -Duser.home="$work/home" -Djava.io.tmpdir="$work/tmp" \
  -jar XEiJ.jar -boot=sc0 -si0="$work/sx.hds" -flrinformed=on -usecanvas=off \
  -saveonexit=off -sound=off > "$out/log.txt" 2>&1 & pid=$!
sleep "${BOOT_WAIT:-45}"
for s in "${scripts[@]}"; do
  sed "s|^shot |shot $out/|" "$s" > "$work/cmd.t"; mv "$work/cmd.t" "$work/cmd"
  while [ -e "$work/cmd" ]; do
    kill -0 "$pid" || { echo "XEiJ が終了した。$out/log.txt を参照" >&2; exit 1; }
    sleep 0.2
  done
done
