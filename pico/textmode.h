/* SPDX-License-Identifier: GPL-3.0-or-later */
/* An 80x32 text screen of 8x15 cells in the 3270 font.
 *
 * RP2040 (textmode.c; no frame buffer: 264 KB is too little): a byte
 * and an RGB222 foreground/background pair for each cell, and a 1-bit
 * font of 256 glyphs.  PicoDVI's colour-terminal encoder turns it into
 * DVI a scanline at a time (dvi_w.c); nothing in it needs the Pico, so
 * the Mac can draw it too.
 *
 * RP2350 (textmode_hstx.c): the same calls, but smooth glyphs in
 * RGB332, kept as cells of ready-drawn glyphs that tm_line() turns into
 * a scanline as HSTX sends it (100x40 at 800x600); the arrays below
 * aren't used. */
#ifndef KIOSK_TEXTMODE_H
#define KIOSK_TEXTMODE_H

#include <stdint.h>

#ifndef TM_COLS
#define TM_COLS 80
#define TM_ROWS 32
#define TM_CW 8
#define TM_CH 15
#endif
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
    TM_BLOCK, TM_BLOCK_UP, TM_BLOCK_DOWN, TM_BLOCK_LEFT, TM_BLOCK_RIGHT,
};

/* Makes tm_font: ASCII from the 3270 font (a pixel is on when the
 * outline covers at least threshold/255 of it), box lines and blocks
 * drawn; codes 0x80-0xFF are given out by tm_glyph. */
void tm_font_init(int threshold);

/* The code to show Unicode character cp with: ASCII as itself, box
 * lines and blocks as the TM_ ones, anything else in the font a code
 * from 0x80 up, made the first time it's asked for; '?' if there's no
 * such character or no codes left. */
uint8_t tm_glyph(uint32_t cp);

/* 0x00RRGGBB to the screen's colours: RGB222, or RGB332 on the RP2350 */
uint8_t tm_rgb(uint32_t xrgb);

void tm_put(int col, int row, uint8_t c, uint8_t fg, uint8_t bg);
void tm_text(int col, int row, const char *s, uint8_t fg, uint8_t bg);
void tm_clear(uint8_t bg);

/* RP2350: scanline y (0 to TM_H-1) into dst, TM_W/4 words */
void tm_line(unsigned y, uint32_t *dst);

/* the pixel at x, y as 0x00RRGGBB, for drawing the screen off the Pico */
uint32_t tm_pixel(int x, int y);

#endif
