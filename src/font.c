/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A small outline rasterizer: non-zero winding, four sub-scanlines per
 * pixel row with exact horizontal coverage, so glyph edges are smooth at
 * any size.  No malloc: it runs on a microcontroller too. */
#include <math.h>
#include <string.h>

#include "font.h"

#define SUB 4                   /* sub-scanlines per pixel row */
#define MAX_EDGES 1024
#define MAX_CROSS 64
#define MAX_W 128               /* widest cell */

typedef struct { float x0, y0, x1, y1; int dir; } edge_t;
typedef struct { float x; int dir; } cross_t;

static edge_t edges[MAX_EDGES];

const font_glyph_t *font_find(const font_t *f, uint32_t cp)
{
    int lo = 0, hi = f->nglyphs - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        uint32_t c = f->glyphs[mid].cp;
        if (c == cp)
            return &f->glyphs[mid];
        if (c < cp)
            lo = mid + 1;
        else
            hi = mid - 1;
    }
    return NULL;
}

static void add_span(float *row, int w, float xa, float xb, float weight)
{
    if (xa < 0) xa = 0;
    if (xb > w) xb = (float)w;
    if (xb <= xa)
        return;
    int ia = (int)xa, ib = (int)xb;
    if (ia == ib) {
        row[ia] += (xb - xa) * weight;
        return;
    }
    row[ia] += ((float)(ia + 1) - xa) * weight;
    for (int i = ia + 1; i < ib; i++)
        row[i] += weight;
    if (ib < w)
        row[ib] += (xb - (float)ib) * weight;
}

void font_raster(const font_t *f, const font_glyph_t *g, float scale,
                 float ox, float oy, uint8_t *out, int cw, int ch)
{
    memset(out, 0, (size_t)cw * ch);
    if (!g || cw > MAX_W)
        return;
    int ne = 0;
    for (int c = 0; c < g->count; c++) {
        const font_contour_t *k = &f->contours[g->first + c];
        for (int i = 0; i < k->count && ne < MAX_EDGES; i++) {
            int a = k->first + i;
            int b = k->first + (i + 1) % k->count;
            float x0 = ox + f->points[2 * a] * scale;
            float y0 = oy - f->points[2 * a + 1] * scale;
            float x1 = ox + f->points[2 * b] * scale;
            float y1 = oy - f->points[2 * b + 1] * scale;
            if (y0 == y1)
                continue;
            edges[ne++] = (edge_t){x0, y0, x1, y1, y1 > y0 ? 1 : -1};
        }
    }
    float row[MAX_W + 1];
    cross_t cr[MAX_CROSS];
    for (int py = 0; py < ch; py++) {
        memset(row, 0, sizeof row);
        for (int s = 0; s < SUB; s++) {
            float sy = py + (s + 0.5f) / SUB;
            int n = 0;
            for (int e = 0; e < ne && n < MAX_CROSS; e++) {
                const edge_t *E = &edges[e];
                float ylo = E->dir > 0 ? E->y0 : E->y1;
                float yhi = E->dir > 0 ? E->y1 : E->y0;
                if (sy < ylo || sy >= yhi)
                    continue;
                float x = E->x0 + (sy - E->y0) * (E->x1 - E->x0)
                          / (E->y1 - E->y0);
                int j = n++;                    /* insertion sort */
                while (j > 0 && cr[j - 1].x > x) {
                    cr[j] = cr[j - 1];
                    j--;
                }
                cr[j] = (cross_t){x, E->dir};
            }
            int wind = 0;
            float start = 0;
            for (int i = 0; i < n; i++) {
                int was = wind;
                wind += cr[i].dir;
                if (was == 0 && wind != 0)
                    start = cr[i].x;
                else if (was != 0 && wind == 0)
                    add_span(row, cw, start, cr[i].x, 1.0f / SUB);
            }
        }
        for (int x = 0; x < cw; x++) {
            float v = row[x] * 255.0f + 0.5f;
            out[py * cw + x] = v > 255 ? 255 : (uint8_t)v;
        }
    }
}
