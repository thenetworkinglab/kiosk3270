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

static int threshold_now = 64;
static float scale, ox, oy;

/* the codes from 0x80 up, and the characters they were made for */
#define FIRST_EXTRA 0x80
static uint32_t extra_cp[256 - FIRST_EXTRA];
static int nextra;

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

static void block(uint8_t c, int x0, int x1, int y0, int y1)
{
    for (int y = 0; y < TM_CH; y++) {
        uint8_t row = 0;
        if (y >= y0 && y < y1)
            for (int x = x0; x < x1; x++)
                row |= 1u << x;
        tm_font[y][c] = row;
    }
}

/* rasterize character cp into code c; 0 if the font hasn't got it */
static int raster(uint8_t c, uint32_t cp)
{
    const font_t *f = &font3270;
    const font_glyph_t *g = font_find(f, cp);
    uint8_t cov[TM_CW * TM_CH];
    if (!g)
        return 0;
    memset(cov, 0, sizeof cov);
    font_raster(f, g, scale, ox, oy, cov, TM_CW, TM_CH);
    for (int y = 0; y < TM_CH; y++) {
        uint8_t row = 0;
        for (int x = 0; x < TM_CW; x++)
            if (cov[y * TM_CW + x] >= threshold_now)
                row |= 1u << x;
        tm_font[y][c] = row;
    }
    return 1;
}

void tm_font_init(int threshold)
{
    const font_t *f = &font3270;
    float sx = (float)TM_CW / f->advance;
    float sy = (float)TM_CH / (f->ascent - f->descent);
    threshold_now = threshold;
    scale = sx < sy ? sx : sy;
    ox = (TM_CW - scale * f->advance) / 2;
    oy = (TM_CH - scale * (f->ascent - f->descent)) / 2
         + scale * f->ascent;

    memset(tm_font, 0, sizeof tm_font);
    nextra = 0;
    for (int c = 33; c < 127; c++)
        raster((uint8_t)c, (uint32_t)c);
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
    block(TM_BLOCK, 0, TM_CW, 0, TM_CH);
    block(TM_BLOCK_UP, 0, TM_CW, 0, TM_CH / 2);
    block(TM_BLOCK_DOWN, 0, TM_CW, TM_CH / 2, TM_CH);
    block(TM_BLOCK_LEFT, 0, TM_CW / 2, 0, TM_CH);
    block(TM_BLOCK_RIGHT, TM_CW / 2, TM_CW, 0, TM_CH);
}

uint8_t tm_glyph(uint32_t cp)
{
    if (cp >= 0x20 && cp < 0x7f)
        return (uint8_t)cp;
    switch (cp) {
    case 0xA0: return ' ';
    case 0x2500: return TM_BOX_H;
    case 0x2502: return TM_BOX_V;
    case 0x250C: return TM_BOX_TL;
    case 0x2510: return TM_BOX_TR;
    case 0x2514: return TM_BOX_BL;
    case 0x2518: return TM_BOX_BR;
    case 0x251C: return TM_BOX_LT;
    case 0x2524: return TM_BOX_RT;
    case 0x252C: return TM_BOX_TT;
    case 0x2534: return TM_BOX_BT;
    case 0x253C: return TM_BOX_X;
    case 0x2588: return TM_BLOCK;
    case 0x2580: return TM_BLOCK_UP;
    case 0x2584: return TM_BLOCK_DOWN;
    case 0x258C: return TM_BLOCK_LEFT;
    case 0x2590: return TM_BLOCK_RIGHT;
    }
    for (int i = 0; i < nextra; i++)
        if (extra_cp[i] == cp)
            return (uint8_t)(FIRST_EXTRA + i);
    if (nextra >= 256 - FIRST_EXTRA)
        return '?';
    uint8_t c = (uint8_t)(FIRST_EXTRA + nextra);
    if (!raster(c, cp))
        return '?';
    extra_cp[nextra++] = cp;
    return c;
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
