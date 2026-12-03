/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Glyph outlines (straight lines, font units, y up) and the rasterizer
 * that turns them into alpha bitmaps of any cell size. */
#ifndef KIOSK_FONT_H
#define KIOSK_FONT_H

#include <stdint.h>

typedef struct { uint16_t cp, first, count; } font_glyph_t;   /* contours */
typedef struct { uint16_t first, count; } font_contour_t;     /* points */

typedef struct {
    int units_per_em, ascent, descent, advance;
    int nglyphs;
    const font_glyph_t *glyphs;        /* sorted by code point */
    const font_contour_t *contours;
    const int16_t *points;             /* x, y pairs */
} font_t;

extern const font_t font3270;

const font_glyph_t *font_find(const font_t *f, uint32_t cp);

/* Rasterize glyph g into out (cw x ch bytes of coverage, 0-255): scaled
 * by scale (pixels per font unit), with the font's origin at (ox, oy)
 * pixels from the cell's top left (y grows down). */
void font_raster(const font_t *f, const font_glyph_t *g, float scale,
                 float ox, float oy, uint8_t *out, int cw, int ch);

#endif
