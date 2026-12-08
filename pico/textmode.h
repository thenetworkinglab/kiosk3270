/* SPDX-License-Identifier: GPL-3.0-or-later */
/* An 80x32 text screen for the RP2040 (no frame buffer: 264 KB is too
 * little): a byte and an RGB222 foreground/background pair for each
 * cell, and a 1-bit font of 256 glyphs, 8x15, made from the 3270 font
 * at boot.  PicoDVI's colour-terminal encoder turns it into DVI a
 * scanline at a time (dvi_w.c); nothing here needs the Pico, so the
 * Mac can draw it too. */
#ifndef KIOSK_TEXTMODE_H
#define KIOSK_TEXTMODE_H

#include <stdint.h>

#define TM_COLS 80
#define TM_ROWS 32
#define TM_CW 8
#define TM_CH 15
#define TM_W (TM_COLS * TM_CW)          /* 640 */
#define TM_H (TM_ROWS * TM_CH)          /* 480 */
#define TM_PLANE_WORDS (TM_ROWS * TM_COLS * 4 / 32)
#define TM_ROW_WORDS (TM_COLS * 4 / 32)

extern uint8_t tm_chars[TM_ROWS * TM_COLS];
extern uint32_t tm_colours[3 * TM_PLANE_WORDS];  /* blue, green, red */
extern uint8_t tm_font[TM_CH][256];              /* bit 0 = left pixel */

/* glyph codes below the ASCII ones, drawn rather than from the font */
enum {
    TM_BOX_H = 1, TM_BOX_V, TM_BOX_TL, TM_BOX_TR, TM_BOX_BL, TM_BOX_BR,
    TM_BOX_LT, TM_BOX_RT, TM_BOX_TT, TM_BOX_BT, TM_BOX_X,
    TM_BLOCK,
};

/* Makes tm_font: ASCII from the 3270 font (a pixel is on when the
 * outline covers at least threshold/255 of it), the rest drawn. */
void tm_font_init(int threshold);

/* 0x00RRGGBB to RGB222 */
uint8_t tm_rgb(uint32_t xrgb);

void tm_put(int col, int row, uint8_t c, uint8_t fg, uint8_t bg);
void tm_text(int col, int row, const char *s, uint8_t fg, uint8_t bg);
void tm_clear(uint8_t bg);

/* the pixel at x, y as 0x00RRGGBB, for drawing the screen off the Pico */
uint32_t tm_pixel(int x, int y);

#endif
