/* ファイル窓、アイコンメンテ、デスクトップで使う絵。45×30 の範囲に描く */
#include "sxw.h"

void draw_box(Canvas *v, int x0, int y0, int x1, int y1, enum color face)
{
    fill(v, x0, y0, x1, y1, K);
    fill(v, x0 + 1, y0 + 1, x1 - 1, y1 - 1, D);
    fill(v, x0 + 1, y0 + 1, x1 - 2, y1 - 2, W);
    fill(v, x0 + 2, y0 + 2, x1 - 2, y1 - 2, face);
}

void draw_paper(Canvas *v, int x, int y)
{
    draw_box(v, x + 12, y + 1, x + 33, y + 28, W);
    for (int i = 0; i < 6; i++) {  /* 折った角 */
        fill(v, x + 28 + i, y + 1 + i, x + 33, y + 1 + i, L);
        dot(v, x + 28 + i, y + 1 + i, K);
    }
    for (int i = 0; i < 5; i++) fill(v, x + 16, y + 9 + 4 * i, x + (i == 4 ? 23 : 29), y + 9 + 4 * i, D);
}

void draw_home(Canvas *v, int x, int y)
{
    for (int i = 0; i < 13; i++) {
        fill(v, x + 22 - i, y + 2 + i, x + 22 + i, y + 2 + i, K);
        if (i > 1) fill(v, x + 24 - i, y + 2 + i, x + 20 + i, y + 2 + i, D);
    }
    draw_box(v, x + 13, y + 14, x + 31, y + 28, L);
    fill(v, x + 20, y + 19, x + 24, y + 26, K);
}

/* 掃除機 */
void draw_cleaner(Canvas *v, int x, int y)
{
    static const int8_t hose[][2] = {{8, 21}, {5, 17}, {6, 12}, {11, 9}, {17, 8}, {22, 10}, {25, 14}};
    for (int pass = 1; pass >= 0; pass--)
        for (size_t i = 0; i + 1 < sizeof hose / sizeof *hose; i++)
            for (int n = 0; n <= 6; n++) {
                int hx = x + hose[i][0] + (hose[i + 1][0] - hose[i][0]) * n / 6;
                int hy = y + hose[i][1] + (hose[i + 1][1] - hose[i][1]) * n / 6;
                fill(v, hx - pass, hy - pass, hx + 1 + pass, hy + 1 + pass, pass ? K : W);
            }
    for (int j = 0; j < 14; j++) {  /* 本体 */
        static const int8_t in[] = {7, 5, 3, 2, 1, 1, 0, 0, 0, 0, 0, 0, 1, 2};
        int l = x + 20 + in[j], r = x + 42 - in[j] / 2;
        fill(v, l, y + 12 + j, r, y + 12 + j, K);
        if (j && j < 13) fill(v, l + 1, y + 12 + j, r - 1, y + 12 + j, j < 4 ? W : j > 10 ? D : L);
    }
    fill(v, x + 24, y + 19, x + 38, y + 19, D);
    for (int k = 0; k < 2; k++) {  /* 車輪 */
        int wx = x + 23 + 13 * k;
        fill(v, wx, y + 24, wx + 4, y + 27, K);
        fill(v, wx + 1, y + 25, wx + 2, y + 26, W);
    }
    draw_box(v, x + 2, y + 21, x + 15, y + 27, L);  /* 吸い込み口 */
}
