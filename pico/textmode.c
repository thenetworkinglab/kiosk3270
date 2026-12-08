/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "textmode.h"

#include <string.h>

#include "font.h"

uint8_t __attribute__((aligned(4))) tm_chars[TM_ROWS * TM_COLS];
uint32_t tm_colours[3 * TM_PLANE_WORDS];
uint8_t __attribute__((aligned(4))) tm_font[TM_CH][256];

/* where box lines run through a cell */
#define MX 3
#define MY 7

static void box(uint8_t c, int left, int right, int up, int down)
{
    for (int y = 0; y < TM_CH; y++) {
        uint8_t row = 0;
        if (y == MY) {
            if (left)
                row |= (1u << (MX + 1)) - 1;    /* x 0..MX */
            if (right)
                row |= (uint8_t)(0xffu << MX);  /* x MX..7 */
        }
        if ((up && y <= MY) || (down && y >= MY))
            row |= 1u << MX;
        tm_font[y][c] = row;
    }
}

void tm_font_init(int threshold)
{
    const font_t *f = &font3270;
    uint8_t cov[TM_CW * TM_CH];
    float sx = (float)TM_CW / f->advance;
    float sy = (float)TM_CH / (f->ascent - f->descent);
    float scale = sx < sy ? sx : sy;
    float ox = (TM_CW - scale * f->advance) / 2;
    float oy = (TM_CH - scale * (f->ascent - f->descent)) / 2
               + scale * f->ascent;

    memset(tm_font, 0, sizeof tm_font);
    for (int c = 33; c < 127; c++) {
        const font_glyph_t *g = font_find(f, (uint32_t)c);
        if (!g)
            continue;
        memset(cov, 0, sizeof cov);
        font_raster(f, g, scale, ox, oy, cov, TM_CW, TM_CH);
        for (int y = 0; y < TM_CH; y++) {
            uint8_t row = 0;
            for (int x = 0; x < TM_CW; x++)
                if (cov[y * TM_CW + x] >= threshold)
                    row |= 1u << x;
            tm_font[y][c] = row;
        }
    }
    box(TM_BOX_H, 1, 1, 0, 0);
    box(TM_BOX_V, 0, 0, 1, 1);
    box(TM_BOX_TL, 0, 1, 0, 1);
    box(TM_BOX_TR, 1, 0, 0, 1);
    box(TM_BOX_BL, 0, 1, 1, 0);
    box(TM_BOX_BR, 1, 0, 1, 0);
    box(TM_BOX_LT, 0, 1, 1, 1);
    box(TM_BOX_RT, 1, 0, 1, 1);
    box(TM_BOX_TT, 1, 1, 0, 1);
    box(TM_BOX_BT, 1, 1, 1, 0);
    box(TM_BOX_X, 1, 1, 1, 1);
    for (int y = 0; y < TM_CH; y++)
        tm_font[y][TM_BLOCK] = 0xff;
}

uint8_t tm_rgb(uint32_t xrgb)
{
    return (uint8_t)(((xrgb >> 18) & 0x30) | ((xrgb >> 12) & 0x0c)
                     | ((xrgb >> 6) & 0x03));
}

void tm_put(int col, int row, uint8_t c, uint8_t fg, uint8_t bg)
{
    if (col < 0 || col >= TM_COLS || row < 0 || row >= TM_ROWS)
        return;
    int i = row * TM_COLS + col;
    int shift = i % 8 * 4;
    uint32_t *w = &tm_colours[i / 8];
    tm_chars[i] = c;
    for (int plane = 0; plane < 3; plane++) {
        uint32_t pair = (fg & 3u) | ((bg & 3u) << 2);
        *w = (*w & ~(0xfu << shift)) | (pair << shift);
        fg >>= 2;
        bg >>= 2;
        w += TM_PLANE_WORDS;
    }
}

void tm_text(int col, int row, const char *s, uint8_t fg, uint8_t bg)
{
    for (; *s; s++)
        tm_put(col++, row, (uint8_t)*s, fg, bg);
}

void tm_clear(uint8_t bg)
{
    for (int r = 0; r < TM_ROWS; r++)
        for (int c = 0; c < TM_COLS; c++)
            tm_put(c, r, ' ', 0, bg);
}

uint32_t tm_pixel(int x, int y)
{
    int i = (y / TM_CH) * TM_COLS + x / TM_CW;
    int on = (tm_font[y % TM_CH][tm_chars[i]] >> (x % TM_CW)) & 1;
    uint32_t out = 0;
    for (int plane = 0; plane < 3; plane++) {
        uint32_t pair = (tm_colours[plane * TM_PLANE_WORDS + i / 8]
                         >> (i % 8 * 4)) & 0xf;
        uint32_t v = on ? pair & 3 : pair >> 2;
        out |= (v * 85) << (plane * 8);
    }
    return out;
}
