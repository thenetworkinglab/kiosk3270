/* SPDX-License-Identifier: GPL-3.0-or-later */
/* textmode.h for the RP2350: the same 80x32 screen of 8x15 cells, but
 * drawn straight into the HSTX frame buffer (hstx_dvi.h), so glyphs are
 * smooth (each pixel mixes foreground and background by how much of it
 * the outline covers) and colours are RGB332.  tm_chars, tm_colours and
 * tm_font aren't used here. */
#include "textmode.h"

#include <math.h>
#include <string.h>

#include "font.h"
#include "hstx_dvi.h"

/* where box lines run through a cell */
#define MX 3
#define MY 7

/* each code's coverage, 0-255 a pixel */
static uint8_t cov[256][TM_CH * TM_CW];

/* Mixing colours by plain coverage makes light text on a dark screen
 * look thin and dim (a pixel half covered gets far less than half the
 * light), so coverage goes through this curve first. */
#ifndef TM_GAMMA
#define TM_GAMMA 2.2f
#endif
static uint8_t curve[256];
static float scale, ox, oy;

#define FIRST_EXTRA 0x80
static uint32_t extra_cp[256 - FIRST_EXTRA];
static int nextra;

static void box(uint8_t c, int left, int right, int up, int down)
{
    uint8_t *g = cov[c];
    memset(g, 0, sizeof cov[0]);
    for (int x = 0; x < TM_CW; x++)
        if ((left && x <= MX) || (right && x >= MX))
            g[MY * TM_CW + x] = 255;
    for (int y = 0; y < TM_CH; y++)
        if ((up && y <= MY) || (down && y >= MY))
            g[y * TM_CW + MX] = 255;
}

static void block(uint8_t c, int x0, int x1, int y0, int y1)
{
    uint8_t *g = cov[c];
    memset(g, 0, sizeof cov[0]);
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++)
            g[y * TM_CW + x] = 255;
}

static int raster(uint8_t c, uint32_t cp)
{
    const font_glyph_t *g = font_find(&font3270, cp);
    if (!g)
        return 0;
    memset(cov[c], 0, sizeof cov[0]);
    font_raster(&font3270, g, scale, ox, oy, cov[c], TM_CW, TM_CH);
    for (int i = 0; i < TM_CH * TM_CW; i++)
        cov[c][i] = curve[cov[c][i]];
    return 1;
}

void tm_font_init(int threshold)
{
    (void)threshold;                    /* smooth: nothing to cut off */
    const font_t *f = &font3270;
    float sx = (float)TM_CW / f->advance;
    float sy = (float)TM_CH / (f->ascent - f->descent);
    scale = sx < sy ? sx : sy;
    ox = (TM_CW - scale * f->advance) / 2;
    oy = (TM_CH - scale * (f->ascent - f->descent)) / 2
         + scale * f->ascent;

    for (int i = 0; i < 256; i++)
        curve[i] = (uint8_t)(255.0f * powf(i / 255.0f, 1.0f / TM_GAMMA)
                             + 0.5f);
    memset(cov, 0, sizeof cov);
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

/* RGB332 to 0-255 a channel, and back to the nearest RGB332 */
static inline void split(uint8_t c, int *r, int *g, int *b)
{
    *r = (c >> 5) * 255 / 7;
    *g = ((c >> 2) & 7) * 255 / 7;
    *b = (c & 3) * 255 / 3;
}

static inline uint8_t join(int r, int g, int b)
{
    return (uint8_t)(((r * 7 + 127) / 255) << 5 | ((g * 7 + 127) / 255) << 2
                     | ((b * 3 + 127) / 255));
}

/* the nearest RGB332, not rounded down */
uint8_t tm_rgb(uint32_t xrgb)
{
    return join((xrgb >> 16) & 0xff, (xrgb >> 8) & 0xff, xrgb & 0xff);
}

void tm_put(int col, int row, uint8_t c, uint8_t fg, uint8_t bg)
{
    if (col < 0 || col >= TM_COLS || row < 0 || row >= TM_ROWS)
        return;
    int fr, fgr, fb, br, bgr, bb;
    split(fg, &fr, &fgr, &fb);
    split(bg, &br, &bgr, &bb);
    const uint8_t *g = cov[c];
    uint8_t *line = &dvi_fb[row * TM_CH * DVI_W + col * TM_CW];
    for (int y = 0; y < TM_CH; y++, line += DVI_W)
        for (int x = 0; x < TM_CW; x++) {
            unsigned a = *g++;
            if (a == 0)
                line[x] = bg;
            else if (a == 255)
                line[x] = fg;
            else
                line[x] = join(br + (fr - br) * (int)a / 255,
                               bgr + (fgr - bgr) * (int)a / 255,
                               bb + (fb - bb) * (int)a / 255);
        }
}

void tm_text(int col, int row, const char *s, uint8_t fg, uint8_t bg)
{
    for (; *s; s++)
        tm_put(col++, row, (uint8_t)*s, fg, bg);
}

void tm_clear(uint8_t bg)
{
    memset(dvi_fb, bg, sizeof dvi_fb);
}

uint32_t tm_pixel(int x, int y)
{
    int r, g, b;
    split(dvi_fb[y * DVI_W + x], &r, &g, &b);
    return (uint32_t)(r << 16 | g << 8 | b);
}
