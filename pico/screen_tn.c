/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "screen_tn.h"

#include <string.h>

#include "textmode.h"

/* what each cell shows now (code, fg, bg; 0 = unknown), so only cells
 * that change are written: core 0 then keeps out of core 1's way */
static uint32_t shown[TM_ROWS * TM_COLS];

static void put(int c, int r, uint8_t ch, uint8_t fg, uint8_t bg)
{
    uint32_t key = 0x1000000u | (uint32_t)ch << 16 | (uint32_t)fg << 8 | bg;
    if (shown[r * TM_COLS + c] == key)
        return;
    shown[r * TM_COLS + c] = key;
    tm_put(c, r, ch, fg, bg);
}

/* the same colours as render.c, in RGB222 */
static uint8_t colour(int c)
{
    static const uint32_t palette[8] = {
        0x2EE62E,                       /* (default: green) */
        0x5C8CFF, 0xFF3C3C, 0xFF5CFF, 0x2EE62E,
        0x40E6E6, 0xFFF040, 0xF8F8F8,
    };
    return tm_rgb(palette[c & 7]);
}

void screen_tn(const tn_t *t, tn_glyph_t *g)
{
    int rows = t->rows < TM_ROWS ? t->rows : TM_ROWS;
    int cols = t->cols < TM_COLS ? t->cols : TM_COLS;
    int top = (TM_ROWS - rows) / 2, left = (TM_COLS - cols) / 2;
    tn_resolve(t, g);
    for (int r = 0; r < TM_ROWS; r++)
        for (int c = 0; c < TM_COLS; c++) {
            int tr = r - top, tc = c - left;
            if (tr < 0 || tr >= rows || tc < 0 || tc >= cols) {
                put(c, r, ' ', 0, 0);
                continue;
            }
            const tn_glyph_t *x = &g[tr * t->cols + tc];
            uint8_t fg = colour(x->fg), bg = 0;
            uint8_t ch = tm_glyph(x->cp);
            if (x->hl & TN_HL_REVERSE) {
                bg = fg;
                fg = 0;
            }
            /* no underlines in a 1-bit font: blanks show as _ */
            if ((x->hl & TN_HL_UNDERSCORE) && ch == ' ')
                ch = '_';
            put(c, r, ch, fg, bg);
        }
}

void screen_status(const char *const *lines, int n, unsigned seed)
{
    int w = 0, h = n + 2;
    for (int i = 0; i < n; i++)
        if ((int)strlen(lines[i]) > w)
            w = (int)strlen(lines[i]);
    w += 4;
    if (w > TM_COLS)
        w = TM_COLS;
    if (h > TM_ROWS)
        h = TM_ROWS;
    seed = seed * 2654435761u;
    int left = (int)((seed >> 8) % (unsigned)(TM_COLS - w + 1));
    int top = (int)((seed >> 20) % (unsigned)(TM_ROWS - h + 1));
    memset(shown, 0, sizeof shown);     /* written here directly */
    uint8_t edge = tm_rgb(0x40E6E6), first = tm_rgb(0xFFF040),
            rest = tm_rgb(0xF8F8F8);

    tm_clear(0);
    for (int x = 1; x < w - 1; x++) {
        tm_put(left + x, top, TM_BOX_H, edge, 0);
        tm_put(left + x, top + h - 1, TM_BOX_H, edge, 0);
    }
    for (int y = 1; y < h - 1; y++) {
        tm_put(left, top + y, TM_BOX_V, edge, 0);
        tm_put(left + w - 1, top + y, TM_BOX_V, edge, 0);
    }
    tm_put(left, top, TM_BOX_TL, edge, 0);
    tm_put(left + w - 1, top, TM_BOX_TR, edge, 0);
    tm_put(left, top + h - 1, TM_BOX_BL, edge, 0);
    tm_put(left + w - 1, top + h - 1, TM_BOX_BR, edge, 0);
    for (int i = 0; i < n && i < h - 2; i++) {
        char line[TM_COLS + 1];
        int k = 0;
        for (const char *s = lines[i]; *s && k < w - 4; s++)
            line[k++] = (*s >= 0x20 && *s < 0x7f) ? *s : '?';
        line[k] = 0;
        tm_text(left + 2, top + 1 + i, line, i ? rest : first, 0);
    }
}
