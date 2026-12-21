#!/usr/bin/env python3
"""東雲フォント 12 ドットの BDF から、Unicode 順に並べた C の表を作る。使い方: mkfont.py <BDF のディレクトリ>"""
import sys

def glyphs(path):
    code, rows = None, None
    for line in open(path, encoding="latin-1"):
        if line.startswith("ENCODING"):
            code = int(line.split()[1])
        elif line.startswith("BITMAP"):
            rows = []
        elif line.startswith("ENDCHAR"):
            yield code, rows
            rows = None
        elif rows is not None:
            v = line.strip()
            rows.append(int(v, 16) << (16 - 4 * len(v)))

d = sys.argv[1]
table = {}
for code, rows in glyphs(d + "/shnmk12.bdf"):
    try:
        u = bytes([code >> 8 | 0x80, code & 0xFF | 0x80]).decode("euc_jp")
    except UnicodeDecodeError:
        continue
    table[ord(u)] = (12, rows)
for code, rows in glyphs(d + "/shnm6x12r.bdf"):   # JIS X 0201 の半角カナ
    if 0xA1 <= code <= 0xDF:
        table[code - 0xA1 + 0xFF61] = (6, rows)
for code, rows in glyphs(d + "/shnm6x12a.bdf"):   # ISO 8859-1
    if 0x20 <= code <= 0x7E or 0xA0 <= code <= 0xFF:
        table[code] = (6, rows)
# JIS の文字と同じ形で、Unicode では別の番号になっている文字
for new, old in {0xFF5E: 0x301C, 0xFF0D: 0x2212, 0x2013: 0x2015, 0x2014: 0x2015,
                 0x2225: 0x2016, 0x2022: 0x30FB, 0x00AD: 0x002D, 0x2010: 0x002D, 0x2011: 0x002D}.items():
    if new not in table and old in table:
        table[new] = table[old]
print("static const struct glyph font12[] = {")
for u in sorted(table):
    w, rows = table[u]
    print("{0x%04X,%d,{%s}}," % (u, w, ",".join("0x%X" % r for r in rows)))
print("};")
