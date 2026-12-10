/* SPDX-License-Identifier: GPL-3.0-or-later */
/* textmode.h for the RP2350, with no frame buffer (800x600 would need
 * 480 KB): the screen is cells, each the number of a "slot", a glyph
 * already drawn smooth in its foreground and background colours (8x15
 * RGB332 pixels).  tm_line() makes a scanline by copying each cell's
 * row of its slot, two words a cell, fast enough to run as each line is
 * sent (hstx_dvi.c).  Slots are shared by every cell showing the same
 * glyph in the same colours, counted, and reused once no cell shows
 * them.  tm_chars, tm_colours and tm_font aren't used here.
 *
 * Nothing here needs the Pico, so the Mac can draw it too. */
#include "textmode.h"

#include <math.h>
#include <string.h>

#include "font.h"

#ifdef KIOSK_HSTX
#include "pico.h"                       /* __not_in_flash_func */
#else
#define __not_in_flash_func(f) f
#endif

#if TM_CW % 4
#error "tm_line copies whole words: TM_CW must be a multiple of 4"
#endif
#define CELL_PX (TM_CW * TM_CH)
#define ROW_WORDS (TM_CW / 4)

/* where box lines run through a cell */
#define MX 3
#define MY 7

/* each glyph code's coverage, 0-255 a pixel */
static uint8_t cov[256][CELL_PX];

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

/* the slots: pixels, what they show (code | fg << 8 | bg << 16 | USED),
 * how many cells show them, and a hash chain to find them by that */
#ifndef TM_SLOTS
#define TM_SLOTS 1536
#endif
#define USED (1u << 24)
#define NONE 0xffff
#define BUCKETS 2048
static uint32_t slot_px[TM_SLOTS][CELL_PX / 4];
static uint32_t slot_key[TM_SLOTS];
static uint16_t slot_refs[TM_SLOTS];
static uint16_t slot_next[TM_SLOTS];
static uint16_t bucket[BUCKETS];
static unsigned hand;                   /* where the next free search starts */

static volatile uint16_t cells[TM_ROWS * TM_COLS];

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
    for (int i = 0; i < CELL_PX; i++)
        cov[c][i] = curve[cov[c][i]];
    return 1;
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

static void draw(unsigned s, uint8_t c, uint8_t fg, uint8_t bg)
{
    int fr, fgr, fb, br, bgr, bb;
    split(fg, &fr, &fgr, &fb);
    split(bg, &br, &bgr, &bb);
    const uint8_t *g = cov[c];
    uint8_t *out = (uint8_t *)slot_px[s];
    for (int i = 0; i < CELL_PX; i++) {
        unsigned a = g[i];
        if (a == 0)
            out[i] = bg;
        else if (a == 255)
            out[i] = fg;
        else
            out[i] = join(br + (fr - br) * (int)a / 255,
                          bgr + (fgr - bgr) * (int)a / 255,
                          bb + (fb - bb) * (int)a / 255);
    }
}

static unsigned hash(uint32_t key)
{
    return (key * 2654435761u) >> 21;   /* 11 bits: BUCKETS */
}

static unsigned find(uint32_t key)
{
    for (unsigned s = bucket[hash(key)]; s != NONE; s = slot_next[s])
        if (slot_key[s] == key)
            return s;
    return NONE;
}

static void unlink_slot(unsigned s)
{
    uint16_t *p = &bucket[hash(slot_key[s])];
    while (*p != NONE && *p != s)
        p = &slot_next[*p];
    if (*p == s)
        *p = slot_next[s];
}

/* a slot showing key, drawn if it's new; NONE if every slot is shown */
static unsigned get(uint32_t key)
{
    unsigned s = find(key);
    if (s != NONE)
        return s;
    for (unsigned n = 0; n < TM_SLOTS; n++) {
        s = hand;
        hand = (hand + 1) % TM_SLOTS;
        if (slot_refs[s] == 0)
            break;
    }
    if (slot_refs[s] != 0)
        return NONE;
    if (slot_key[s] & USED)
        unlink_slot(s);
    draw(s, (uint8_t)key, (uint8_t)(key >> 8), (uint8_t)(key >> 16));
    slot_key[s] = key;
    unsigned h = hash(key);
    slot_next[s] = bucket[h];
    bucket[h] = (uint16_t)s;
    return s;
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

    /* every cell starts as slot 0: a black space */
    memset(slot_key, 0, sizeof slot_key);
    memset(slot_refs, 0, sizeof slot_refs);
    memset(bucket, 0xff, sizeof bucket);
    hand = 0;
    unsigned s = get(' ' | USED);
    slot_refs[s] = TM_ROWS * TM_COLS;
    for (int i = 0; i < TM_ROWS * TM_COLS; i++)
        cells[i] = (uint16_t)s;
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

/* Rounded down, not to the nearest: with only four blues, the green's
 * little blue (0x2E) would round up to 85 and turn it pale mint; down,
 * it stays phosphor green (36, 255, 0), and red and yellow stay pure. */
uint8_t tm_rgb(uint32_t xrgb)
{
    return (uint8_t)(((xrgb >> 16) & 0xe0) | ((xrgb >> 11) & 0x1c)
                     | ((xrgb >> 6) & 0x03));
}

void tm_put(int col, int row, uint8_t c, uint8_t fg, uint8_t bg)
{
    if (col < 0 || col >= TM_COLS || row < 0 || row >= TM_ROWS)
        return;
    uint32_t key = c | (uint32_t)fg << 8 | (uint32_t)bg << 16 | USED;
    int i = row * TM_COLS + col;
    unsigned old = cells[i];
    if (slot_key[old] == key)
        return;
    unsigned s = get(key);
    if (s == NONE)
        return;                         /* more looks on screen than slots */
    slot_refs[s]++;
    __sync_synchronize();               /* pixels drawn before they're shown */
    cells[i] = (uint16_t)s;
    slot_refs[old]--;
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

void __not_in_flash_func(tm_line)(unsigned y, uint32_t *dst)
{
    unsigned row = y / TM_CH, line = y % TM_CH;
    const volatile uint16_t *cell = &cells[row * TM_COLS];
    for (unsigned k = 0; k < TM_COLS; k++) {
        const uint32_t *p = &slot_px[cell[k]][line * ROW_WORDS];
        for (unsigned w = 0; w < ROW_WORDS; w++)
            *dst++ = p[w];
    }
}

uint32_t tm_pixel(int x, int y)
{
    unsigned s = cells[(y / TM_CH) * TM_COLS + x / TM_CW];
    uint8_t c = ((const uint8_t *)slot_px[s])[(y % TM_CH) * TM_CW
                                              + x % TM_CW];
    int r, g, b;
    split(c, &r, &g, &b);
    return (uint32_t)(r << 16 | g << 8 | b);
}
