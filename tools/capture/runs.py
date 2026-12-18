#!/usr/bin/env python3
"""画像の一部を、行ごとの「開始位置+長さ:色」で表示する。同じ行が続くときはまとめる。
使い方: runs.py 画像 x y 幅 高さ   (位置は x,y からの相対)"""
import sys
from itertools import groupby
from PIL import Image

f, x0, y0, w, h = sys.argv[1], *map(int, sys.argv[2:6])
im = Image.open(f).convert("RGB")
if min(x0, y0) < 0 or min(w, h) < 1 or x0 + w > im.width or y0 + h > im.height:
    sys.exit(f"範囲が画像 ({im.width}x{im.height}) の外に出ている")
cols = sorted({c for _, c in im.getcolors(im.width * im.height)}, key=sum)
name = {c: "KGDLW"[i] if len(cols) == 5 else str(i) for i, c in enumerate(sorted(cols, key=lambda c: (sum(c), c)))}
print({v: "#%02x%02x%02x" % k for k, v in name.items()})
rows = []
for y in range(h):
    s = [name[im.getpixel((x0 + x, y0 + y))] for x in range(w)]
    out, p = [], 0
    for c, g in groupby(s):
        n = len(list(g))
        out.append(f"{p}+{n}:{c}")
        p += n
    rows.append(" ".join(out))
y = 0
for r, g in groupby(rows):
    n = len(list(g))
    print(f"{y}" + (f"-{y + n - 1}" if n > 1 else ""), r)
    y += n
