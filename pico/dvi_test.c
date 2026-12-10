/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The test picture on a Pico 2 W (RP2350): the text test screen at
 * 800x600 through HSTX, to check the board, the cable and the monitor
 * before anything else.  Also says what it's doing on USB serial. */
#include <stdio.h>

#include "pico/stdlib.h"

#include "hstx_dvi.h"
#include "test_screen.h"
#include "textmode.h"

int main(void)
{
    tm_font_init(0);
    test_screen();
    dvi_start(tm_line);                 /* the clock change comes first */
    stdio_init_all();

    uint32_t last = 0;
    for (;;) {
        uint32_t n = dvi_frames();
        if (n / 60 != last / 60 || last == 0) {
            test_screen_tick(n / 60, n);
            printf("kiosk3270 dvi_test: up %lu s, %lu frames\n",
                   (unsigned long)(n / 60), (unsigned long)n);
            last = n ? n : 1;
        }
        if (dvi_check())
            printf("kiosk3270 dvi_test: picture restarted (%lu so far)\n",
                   (unsigned long)dvi_restarts());
        sleep_ms(50);
    }
}
