/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The test picture on a Pico W (RP2040): text mode through PicoDVI.
 * Also says what it's doing on USB serial. */
#include <stdio.h>

#include "pico/stdlib.h"

#include "dvi_w.h"
#include "test_screen.h"
#include "textmode.h"

int main(void)
{
    tm_font_init(64);
    test_screen();
    dvi_w_start();
    stdio_init_all();

    uint32_t last = 0;
    for (;;) {
        uint32_t n = dvi_w_frames();
        if (n / 60 != last / 60 || last == 0) {
            test_screen_tick(n / 60, n);
            printf("kiosk3270 dvi_test_w: up %lu s, %lu frames\n",
                   (unsigned long)(n / 60), (unsigned long)n);
            last = n ? n : 1;
        }
        sleep_ms(50);
    }
}
