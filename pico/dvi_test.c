/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A test picture for the Pico 2 W's DVI output: a white border on the
 * edge pixels, the eight 3270 colours, a big title and 80 columns of
 * 3270 font, and a seconds counter to show it's live.  Also says what
 * it's doing on USB serial. */
#include <stdio.h>
#include <string.h>

#include "pico/stdlib.h"

#include "hstx_dvi.h"
#include "font.h"

static const uint32_t colours[8] = {
    0x5C8CFF, 0xFF3C3C, 0xFF5CFF, 0x2EE62E,     /* blue red pink green */
    0x40E6E6, 0xFFF040, 0xF8F8F8, 0x808080,     /* turq yellow white grey */
};
static const char *const names[8] = {
    "BLUE", "RED", "PINK", "GREEN", "TURQ", "YELLOW", "WHITE", "GREY",
};

static void fill(int x, int y, int w, int h, uint32_t xrgb)
{
    uint8_t c = dvi_rgb(xrgb);
    for (int j = y; j < y + h; j++)
        memset(&dvi_fb[j * DVI_W + x], c, (size_t)w);
}

static uint32_t mix(uint32_t fg, uint32_t bg, int a)
{
    uint32_t out = 0;
    for (int s = 0; s < 24; s += 8) {
        int f = (fg >> s) & 0xff, b = (bg >> s) & 0xff;
        out |= (uint32_t)((f * a + b * (255 - a)) / 255) << s;
    }
    return out;
}

/* the cell height for a cw-wide cell, as render_fit works it out */
static int cell_h(int cw)
{
    const font_t *f = &font3270;
    return (cw * (f->ascent - f->descent) + f->advance / 2) / f->advance;
}

/* ASCII text in the 3270 font, cw pixels a character; returns x after */
static int text(int x, int y, int cw, const char *s, uint32_t fg,
                uint32_t bg)
{
    static uint8_t cov[64 * 128];
    const font_t *f = &font3270;
    int ch = cell_h(cw);
    float sx = (float)cw / f->advance;
    float sy = (float)ch / (f->ascent - f->descent);
    float scale = sx < sy ? sx : sy;
    float ox = (cw - scale * f->advance) / 2;
    float oy = (ch - scale * (f->ascent - f->descent)) / 2
               + scale * f->ascent;
    for (; *s; s++, x += cw) {
        const font_glyph_t *g = font_find(f, (unsigned char)*s);
        memset(cov, 0, (size_t)(cw * ch));
        if (g)
            font_raster(f, g, scale, ox, oy, cov, cw, ch);
        for (int j = 0; j < ch; j++)
            for (int i = 0; i < cw; i++)
                if (x + i < DVI_W && y + j < DVI_H)
                    dvi_fb[(y + j) * DVI_W + x + i] =
                        dvi_rgb(mix(fg, bg, cov[j * cw + i]));
    }
    return x;
}

int main(void)
{
    /* the clock change in dvi_start comes first, so USB serial
     * (started after) runs at the right speed */
    dvi_start();
    stdio_init_all();

    /* border: the edge pixels must all show */
    fill(0, 0, DVI_W, DVI_H, 0xF8F8F8);
    fill(1, 1, DVI_W - 2, DVI_H - 2, 0x000000);

    /* colour bars, named */
    int bw = (DVI_W - 16) / 8;
    for (int i = 0; i < 8; i++) {
        fill(8 + i * bw, 8, bw - 4, 56, colours[i]);
        text(8 + i * bw + 4, 68, 8, names[i], colours[i], 0);
    }

    /* the title, big */
    int y = 100;
    text(24, y, 32, "kiosk3270", 0x2EE62E, 0);
    y += cell_h(32) + 8;
    text(24, y, 12, "Pico 2 W  +  HSTX DVI", 0x40E6E6, 0);
    y += cell_h(12) + 16;

    /* 80 columns at 8 pixels: this is the kiosk's 80-column size */
    int ch8 = cell_h(8);
    text(0, y, 8, "1234567890123456789012345678901234567890"
                  "1234567890123456789012345678901234567890",
         0xFFF040, 0);
    y += ch8;
    text(0, y, 8, "The quick brown fox jumps over the lazy dog. "
                  "0123456789!\"#$%&'()*+,-./:;<=>?@[\\]",
         0xF8F8F8, 0);
    y += ch8;
    text(0, y, 8, "THE QUICK BROWN FOX JUMPS OVER THE LAZY DOG. "
                  "abcdefghijklmnopqrstuvwxyz {|}~ ^_`",
         0x2EE62E, 0);
    y += ch8;
    char line[96];
    snprintf(line, sizeof line, "640x480 60 Hz, RGB332, 80x%d cells of "
             "8x%d at this size", DVI_H / ch8, ch8);
    text(0, y, 8, line, 0x5C8CFF, 0);
    y += ch8 * 2;

    int ylive = y;
    uint32_t last = 0;
    for (;;) {
        uint32_t n = dvi_frames();
        if (n / 60 != last / 60 || last == 0) {
            snprintf(line, sizeof line, "UP %lu s   FRAMES %lu   ",
                     (unsigned long)(n / 60), (unsigned long)n);
            text(24, ylive, 16, line, 0xFF5CFF, 0);
            printf("kiosk3270 dvi_test: %s\n", line);
            last = n ? n : 1;
        }
        if (dvi_check())
            printf("kiosk3270 dvi_test: picture restarted (%lu so far)\n",
                   (unsigned long)dvi_restarts());
        sleep_ms(50);
    }
}
