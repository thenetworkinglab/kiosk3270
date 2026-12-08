/* SPDX-License-Identifier: GPL-3.0-or-later */
/* DVI on the RP2040 with PicoDVI: the system clock runs at the TMDS
 * bit rate (252 MHz for 640x480 60 Hz), and core 1 does nothing but
 * encode the text screen a scanline at a time and keep the PIO fed.
 * Everything core 1 runs is in RAM: a wait for flash while core 0 is
 * busy in it makes a line late, which shows as a flash of red (the
 * last of the three colours made). */
#include "dvi_w.h"

#include "hardware/clocks.h"
#include "hardware/structs/bus_ctrl.h"
#include "hardware/vreg.h"
#include "pico/multicore.h"
#include "pico/stdlib.h"

#include "common_dvi_pin_configs.h"
#include "dvi.h"
#include "dvi_serialiser.h"
#include "tmds_encode_font_2bpp.h"
#include "util_queue_u32_inline.h"

#include "textmode.h"

static struct dvi_inst dvi0;
static volatile uint32_t frames;

static void __not_in_flash_func(core1_main)(void)
{
    dvi_register_irqs_this_core(&dvi0, DMA_IRQ_0);
    dvi_start(&dvi0);
    for (;;) {
        /* counters, not y / TM_CH: the RP2040 divides in a library
         * routine, and that might be in flash */
        const uint8_t *chars = tm_chars;
        const uint32_t *colours = tm_colours;
        uint line = 0;
        for (uint y = 0; y < TM_H; y++) {
            uint32_t *tmdsbuf;
            queue_remove_blocking_u32(&dvi0.q_tmds_free, &tmdsbuf);
            for (uint plane = 0; plane < 3; plane++)
                tmds_encode_font_2bpp(chars,
                    colours + plane * TM_PLANE_WORDS,
                    tmdsbuf + plane * (TM_W / DVI_SYMBOLS_PER_WORD),
                    TM_W, tm_font[line]);
            queue_add_blocking_u32(&dvi0.q_tmds_valid, &tmdsbuf);
            if (++line == TM_CH) {
                line = 0;
                chars += TM_COLS;
                colours += TM_ROW_WORDS;
            }
        }
        frames++;
    }
}

void dvi_w_start(void)
{
    /* 252 MHz wants a little more core voltage */
    vreg_set_voltage(VREG_VOLTAGE_1_20);
    sleep_ms(10);
    set_sys_clock_khz(dvi_timing_640x480p_60hz.bit_clk_khz, true);

    dvi0.timing = &dvi_timing_640x480p_60hz;
    dvi0.ser_cfg = pico_sock_cfg;          /* GP12-19, as the PiCowbell */
    dvi_init(&dvi0, next_striped_spin_lock_num(),
             next_striped_spin_lock_num());

    hw_set_bits(&bus_ctrl_hw->priority, BUSCTRL_BUS_PRIORITY_PROC1_BITS);
    multicore_launch_core1(core1_main);
}

uint32_t dvi_w_frames(void)
{
    return frames;
}
