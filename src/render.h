/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Draws a tn_t screen into a 32-bit pixel buffer (0x00RRGGBB), at the
 * display's own resolution: the cells are as big as the screen allows,
 * the glyphs are rasterized to fit them, and the grid is centred. */
#ifndef KIOSK_RENDER_H
#define KIOSK_RENDER_H

#include <stdint.h>

#include "tn3270.h"

typedef struct {
    uint32_t *pix;
    int w, h, stride;               /* stride in pixels */
} fb_t;

#ifndef RENDER_CACHE_BYTES
#define RENDER_CACHE_BYTES (4 * 1024 * 1024)
#endif
#define RENDER_CACHE_GLYPHS 320

typedef struct {
    int rows, cols;                 /* the grid drawn last */
    int cw, ch, x0, y0;             /* cell size and the grid's corner */
    float scale, ox, oy;            /* font units -> pixels */
    int line;                       /* box-drawing line thickness */
    /* rasterized glyphs for this cell size */
    int ncache;
    uint32_t cache_cp[RENDER_CACHE_GLYPHS];
    uint32_t cache_off[RENDER_CACHE_GLYPHS];
    uint8_t pool[RENDER_CACHE_BYTES];
    uint32_t pool_used;
    /* what each cell shows now, so only changes are drawn */
    tn_glyph_t shown[TN_MAX_CELLS];
    tn_glyph_t next[TN_MAX_CELLS];
    int valid;
} render_t;

/* The cell size for cols columns on a w-pixel-wide screen, and the rows
 * that then fit in h pixels: the font's own shape, no stretching. */
void render_fit(int w, int h, int cols, int *rows);

/* Draw the screen; only cells that changed unless full.  Returns the
 * number of cells drawn. */
int render_screen(render_t *r, const fb_t *fb, const tn_t *t, int full);

#endif
