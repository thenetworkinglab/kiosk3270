/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The text-mode test picture, shared by the Pico W firmware and the
 * Mac preview. */
#include "test_screen.h"

#include <stdio.h>

#include "textmode.h"

static const uint32_t colours[8] = {
    0x5C8CFF, 0xFF3C3C, 0xFF5CFF, 0x2EE62E,
    0x40E6E6, 0xFFF040, 0xF8F8F8, 0x808080,
};
static const char *const names[8] = {
    "BLUE", "RED", "PINK", "GREEN", "TURQ", "YELLOW", "WHITE", "GREY",
};

void test_screen(void)
{
    uint8_t white = tm_rgb(0xF8F8F8), black = 0;
    uint8_t green = tm_rgb(0x2EE62E), turq = tm_rgb(0x40E6E6);
    uint8_t yellow = tm_rgb(0xFFF040), blue = tm_rgb(0x5C8CFF);

    tm_clear(black);
    /* a frame on the outermost cells: all four edges must show */
    for (int c = 1; c < TM_COLS - 1; c++) {
        tm_put(c, 0, TM_BOX_H, white, black);
        tm_put(c, TM_ROWS - 1, TM_BOX_H, white, black);
    }
    for (int r = 1; r < TM_ROWS - 1; r++) {
        tm_put(0, r, TM_BOX_V, white, black);
        tm_put(TM_COLS - 1, r, TM_BOX_V, white, black);
    }
    tm_put(0, 0, TM_BOX_TL, white, black);
    tm_put(TM_COLS - 1, 0, TM_BOX_TR, white, black);
    tm_put(0, TM_ROWS - 1, TM_BOX_BL, white, black);
    tm_put(TM_COLS - 1, TM_ROWS - 1, TM_BOX_BR, white, black);

    tm_text(3, 2, "kiosk3270", green, black);
    tm_text(14, 2, "Pico W (RP2040) + PicoDVI text mode", turq, black);

    /* colour bars: blocks of each colour, named underneath */
    for (int i = 0; i < 8; i++) {
        uint8_t col = tm_rgb(colours[i]);
        for (int r = 4; r < 8; r++)
            for (int c = 0; c < 8; c++)
                tm_put(3 + i * 9 + c, r, TM_BLOCK, col, black);
        tm_text(3 + i * 9, 8, names[i], col, black);
    }

    /* a ruler and the character set, 78 columns inside the frame */
    tm_text(1, 10, "1234567890123456789012345678901234567890"
                   "12345678901234567890123456789012345678", yellow, black);
    tm_text(1, 12, "The quick brown fox jumps over the lazy dog. "
                   "0123456789!\"#$%&'()*+,-./:;<=", white, black);
    tm_text(1, 13, "THE QUICK BROWN FOX JUMPS OVER THE LAZY DOG. "
                   ">?@[\\]^_`{|}~ abcdefghijklmnopq", green, black);

    /* a box like the NEWS screens draw */
    int x0 = 3, y0 = 15, w = 40, h = 6;
    for (int c = x0 + 1; c < x0 + w - 1; c++) {
        tm_put(c, y0, TM_BOX_H, turq, black);
        tm_put(c, y0 + 2, TM_BOX_H, turq, black);
        tm_put(c, y0 + h - 1, TM_BOX_H, turq, black);
    }
    for (int r = y0 + 1; r < y0 + h - 1; r++) {
        tm_put(x0, r, TM_BOX_V, turq, black);
        tm_put(x0 + w - 1, r, TM_BOX_V, turq, black);
    }
    tm_put(x0, y0, TM_BOX_TL, turq, black);
    tm_put(x0 + w - 1, y0, TM_BOX_TR, turq, black);
    tm_put(x0, y0 + 2, TM_BOX_LT, turq, black);
    tm_put(x0 + w - 1, y0 + 2, TM_BOX_RT, turq, black);
    tm_put(x0, y0 + h - 1, TM_BOX_BL, turq, black);
    tm_put(x0 + w - 1, y0 + h - 1, TM_BOX_BR, turq, black);
    tm_text(x0 + 2, y0 + 1, "HEADLINES", yellow, black);
    tm_text(x0 + 2, y0 + 3, "Box lines drawn into the cells", white,
            black);
    tm_text(x0 + 2, y0 + 4, "80x32 at 640x480, 60 Hz", blue, black);

    /* reverse video, like a 3270 field */
    tm_text(47, 16, " REVERSE ", black, green);
    tm_text(47, 18, " WHITE ON BLUE ", white, tm_rgb(0x0000AA));
}

void test_screen_tick(unsigned long seconds, unsigned long frames)
{
    char line[64];
    snprintf(line, sizeof line, "UP %lu s   FRAMES %lu   ", seconds,
             frames);
    tm_text(3, 23, line, tm_rgb(0xFF5CFF), 0);
}
