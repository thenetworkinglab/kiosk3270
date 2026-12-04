/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdio.h>
#include <string.h>

#include "font.h"
#include "render.h"

/* 3279 colours, index TN_BLUE..TN_WHITE */
static const uint32_t palette[8] = {
    0x000000,                       /* (default: resolved before here) */
    0x5C8CFF,                       /* blue */
    0xFF3C3C,                       /* red */
    0xFF5CFF,                       /* pink */
    0x2EE62E,                       /* green */
    0x40E6E6,                       /* turquoise */
    0xFFF040,                       /* yellow */
    0xF8F8F8,                       /* white */
};
#define BG 0x000000

void render_fit(int w, int h, int cols, int *rows)
{
    const font_t *f = &font3270;
    int cw = w / cols;
    int ch = (cw * (f->ascent - f->descent) + f->advance / 2) / f->advance;
    if (ch < 1)
        ch = 1;
    *rows = h / ch;
}

static void layout(render_t *r, const fb_t *fb, int rows, int cols)
{
    const font_t *f = &font3270;
    r->rows = rows;
    r->cols = cols;
    r->cw = fb->w / cols;
    r->ch = fb->h / rows;
    r->x0 = (fb->w - r->cw * cols) / 2;
    r->y0 = (fb->h - r->ch * rows) / 2;
    float sx = (float)r->cw / f->advance;
    float sy = (float)r->ch / (f->ascent - f->descent);
    r->scale = sx < sy ? sx : sy;
    r->ox = (r->cw - r->scale * f->advance) / 2;
    r->oy = (r->ch - r->scale * (f->ascent - f->descent)) / 2
            + r->scale * f->ascent;
    r->line = (r->cw + 4) / 9;
    if (r->line < 1)
        r->line = 1;
    r->ncache = 0;
    r->pool_used = 0;
    r->valid = 0;
}

static const uint8_t *glyph(render_t *r, uint32_t cp)
{
    for (int i = 0; i < r->ncache; i++)
        if (r->cache_cp[i] == cp)
            return r->pool + r->cache_off[i];
    uint32_t need = (uint32_t)(r->cw * r->ch);
    const font_t *f = &font3270;
    const font_glyph_t *g = font_find(f, cp);
    if (!g)
        g = font_find(f, '?');
    if (r->ncache >= RENDER_CACHE_GLYPHS
            || r->pool_used + need > RENDER_CACHE_BYTES) {
        r->ncache = 0;                  /* full: start again */
        r->pool_used = 0;
    }
    uint8_t *out = r->pool + r->pool_used;
    font_raster(f, g, r->scale, r->ox, r->oy, out, r->cw, r->ch);
    r->cache_cp[r->ncache] = cp;
    r->cache_off[r->ncache++] = r->pool_used;
    r->pool_used += need;
    return out;
}

static void fill(const fb_t *fb, int x, int y, int w, int h, uint32_t c)
{
    for (int j = 0; j < h; j++) {
        uint32_t *p = fb->pix + (size_t)(y + j) * fb->stride + x;
        for (int i = 0; i < w; i++)
            p[i] = c;
    }
}

static uint32_t blend(uint32_t bg, uint32_t fg, unsigned a)
{
    uint32_t out = 0;
    for (int s = 0; s < 24; s += 8) {
        unsigned b = (bg >> s) & 0xFF, f = (fg >> s) & 0xFF;
        out |= ((b * (255 - a) + f * a + 127) / 255) << s;
    }
    return out;
}

/* Box drawing and blocks, drawn so they meet the next cell exactly.
 * Bits: 1 left, 2 right, 4 up, 8 down. */
static int box_arms(uint32_t cp)
{
    switch (cp) {
    case 0x2500: return 1 | 2;          /* ─ */
    case 0x2502: return 4 | 8;          /* │ */
    case 0x250C: return 2 | 8;          /* ┌ */
    case 0x2510: return 1 | 8;          /* ┐ */
    case 0x2514: return 2 | 4;          /* └ */
    case 0x2518: return 1 | 4;          /* ┘ */
    case 0x251C: return 4 | 8 | 2;      /* ├ */
    case 0x2524: return 4 | 8 | 1;      /* ┤ */
    case 0x252C: return 1 | 2 | 8;      /* ┬ */
    case 0x2534: return 1 | 2 | 4;      /* ┴ */
    case 0x253C: return 15;             /* ┼ */
    }
    return 0;
}

static int drawn(render_t *r, const fb_t *fb, int x, int y, uint32_t cp,
                 uint32_t fg)
{
    int cw = r->cw, ch = r->ch, t = r->line;
    int arms = box_arms(cp);
    if (arms) {
        int mx = (cw - t) / 2, my = (ch - t) / 2;
        if (arms & 1) fill(fb, x, y + my, mx + t, t, fg);
        if (arms & 2) fill(fb, x + mx, y + my, cw - mx, t, fg);
        if (arms & 4) fill(fb, x + mx, y, t, my + t, fg);
        if (arms & 8) fill(fb, x + mx, y + my, t, ch - my, fg);
        return 1;
    }
    switch (cp) {
    case 0x2588: fill(fb, x, y, cw, ch, fg); return 1;              /* █ */
    case 0x2580: fill(fb, x, y, cw, ch / 2, fg); return 1;          /* ▀ */
    case 0x2584: fill(fb, x, y + ch / 2, cw, ch - ch / 2, fg);       /* ▄ */
        return 1;
    case 0x258C: fill(fb, x, y, cw / 2, ch, fg); return 1;          /* ▌ */
    case 0x2590: fill(fb, x + cw / 2, y, cw - cw / 2, ch, fg);       /* ▐ */
        return 1;
    }
    return 0;
}

static void cell(render_t *r, const fb_t *fb, int row, int col,
                 const tn_glyph_t *g)
{
    int x = r->x0 + col * r->cw, y = r->y0 + row * r->ch;
    uint32_t fg = palette[g->fg & 7], bg = BG;
    if (g->hl & TN_HL_REVERSE) {
        bg = fg;
        fg = BG;
    }
    fill(fb, x, y, r->cw, r->ch, bg);
    if (g->cp != 0x20 && !drawn(r, fb, x, y, g->cp, fg)) {
        const uint8_t *a = glyph(r, g->cp);
        for (int j = 0; j < r->ch; j++) {
            uint32_t *p = fb->pix + (size_t)(y + j) * fb->stride + x;
            const uint8_t *s = a + j * r->cw;
            for (int i = 0; i < r->cw; i++)
                if (s[i])
                    p[i] = s[i] == 255 ? fg : blend(bg, fg, s[i]);
        }
    }
    if (g->hl & TN_HL_UNDERSCORE)
        fill(fb, x, y + r->ch - r->line, r->cw, r->line, fg);
}

void render_overlay(render_t *r, const char *const *lines, int n)
{
    if (n > RENDER_OVERLAY_LINES)
        n = RENDER_OVERLAY_LINES;
    r->noverlay = n;
    for (int i = 0; i < n; i++)
        snprintf(r->overlay[i], sizeof r->overlay[i], "%s", lines[i]);
}

/* the overlay's box, put into the cells about to be drawn */
static void put_overlay(render_t *r, tn_glyph_t *g, int rows, int cols)
{
    int w = 0, h = r->noverlay + 2;
    for (int i = 0; i < r->noverlay; i++)
        if ((int)strlen(r->overlay[i]) > w)
            w = (int)strlen(r->overlay[i]);
    w += 4;
    if (!r->noverlay || w > cols || h > rows)
        return;
    int top = rows - h - (rows > h + 1), left = cols - w - (cols > w + 1);
    if (r->overlay_move) {
        top = (rows - h) * r->overlay_fy / 1000;
        left = (cols - w) * r->overlay_fx / 1000;
    }
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            tn_glyph_t *c = &g[(top + y) * cols + left + x];
            int edge_y = y == 0 || y == h - 1, edge_x = x == 0 || x == w - 1;
            c->hl = 0;
            c->fg = TN_TURQUOISE;
            if (edge_y && edge_x)
                c->cp = y == 0 ? (x == 0 ? 0x250C : 0x2510)
                               : (x == 0 ? 0x2514 : 0x2518);
            else if (edge_y)
                c->cp = 0x2500;
            else if (edge_x)
                c->cp = 0x2502;
            else {
                const char *line = r->overlay[y - 1];
                int i = x - 2;
                c->cp = i >= 0 && i < (int)strlen(line)
                        ? (uint32_t)(unsigned char)line[i] : 0x20;
                if (c->cp < 0x20 || c->cp > 0x7E)
                    c->cp = '?';
                c->fg = y == 1 ? TN_YELLOW : TN_WHITE;
            }
        }
}

int render_screen(render_t *r, const fb_t *fb, const tn_t *t, int full)
{
    if (t->rows != r->rows || t->cols != r->cols
            || fb->w / t->cols != r->cw || fb->h / t->rows != r->ch)
        layout(r, fb, t->rows, t->cols);
    if (!r->valid || full) {
        fill(fb, 0, 0, fb->w, fb->h, BG);
        r->valid = 0;
    }
    tn_resolve(t, r->next);
    put_overlay(r, r->next, t->rows, t->cols);
    r->dirty_y0 = r->valid ? fb->h : 0;
    r->dirty_y1 = r->valid ? 0 : fb->h;
    int n = t->rows * t->cols, drew = 0;
    for (int p = 0; p < n; p++) {
        const tn_glyph_t *g = &r->next[p];
        const tn_glyph_t *was = &r->shown[p];
        if (r->valid && g->cp == was->cp && g->fg == was->fg
                && g->hl == was->hl)
            continue;
        cell(r, fb, p / t->cols, p % t->cols, g);
        r->shown[p] = *g;
        drew++;
        int y = r->y0 + p / t->cols * r->ch;
        if (y < r->dirty_y0)
            r->dirty_y0 = y;
        if (y + r->ch > r->dirty_y1)
            r->dirty_y1 = y + r->ch;
    }
    r->valid = 1;
    return drew;
}
