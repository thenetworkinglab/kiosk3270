/* SPDX-License-Identifier: GPL-3.0-or-later */
/* DVI on HSTX, after the dvi_out_hstx_encoder example in
 * raspberrypi/pico-examples: two DMA channels take turns feeding the
 * HSTX FIFO a scanline each (sync symbols as raw words, pixels through
 * HSTX's own TMDS encoder), and an interrupt aims the idle one at the
 * line after next.  Unlike the example:
 *
 *  - an active line is one transfer (commands and pixels together in a
 *    line buffer), so the interrupt has a whole line to answer in, not
 *    the microsecond or so between the two halves;
 *  - there's no frame buffer: the interrupt asks for the line's pixels
 *    (dvi_line_fn) as it sets the channel up;
 *  - it all runs on core 1, which does nothing else, so nothing on core
 *    0 (Wi-Fi, lwIP, USB) can make it late;
 *  - if it's ever late anyway, it starts again. */
#include "hstx_dvi.h"

#include <string.h>

#include "hardware/clocks.h"
#include "hardware/dma.h"
#include "hardware/gpio.h"
#include "hardware/irq.h"
#include "hardware/resets.h"
#include "hardware/structs/bus_ctrl.h"
#include "hardware/structs/hstx_ctrl.h"
#include "hardware/structs/hstx_fifo.h"
#include "hardware/sync.h"
#include "hardware/vreg.h"
#include "pico/multicore.h"
#include "pico/stdlib.h"

/* TMDS control symbols: blue lane carries hsync (bit 0), vsync (bit 1) */
#define TMDS_CTRL_00 0x354u
#define TMDS_CTRL_01 0x0abu
#define TMDS_CTRL_10 0x154u
#define TMDS_CTRL_11 0x2abu

#define SYNC_V0_H0 (TMDS_CTRL_00 | (TMDS_CTRL_00 << 10) | (TMDS_CTRL_00 << 20))
#define SYNC_V0_H1 (TMDS_CTRL_01 | (TMDS_CTRL_00 << 10) | (TMDS_CTRL_00 << 20))
#define SYNC_V1_H0 (TMDS_CTRL_10 | (TMDS_CTRL_00 << 10) | (TMDS_CTRL_00 << 20))
#define SYNC_V1_H1 (TMDS_CTRL_11 | (TMDS_CTRL_00 << 10) | (TMDS_CTRL_00 << 20))

/* 800x600 60 Hz (VESA), 40 MHz pixels, both syncs positive: a sync bit
 * is 1 during its pulse */
#define CLOCK_KHZ 200000                /* 5 HSTX clocks a pixel */
#define H_FRONT 40
#define H_SYNC  128
#define H_BACK  88
#define H_ACTIVE DVI_W
#define V_FRONT 1
#define V_SYNC  4
#define V_BACK  23
#define V_ACTIVE DVI_H
#define V_TOTAL (V_FRONT + V_SYNC + V_BACK + V_ACTIVE)

#define NO_SYNC SYNC_V0_H0
#define HSYNC   SYNC_V0_H1
#define VSYNC   SYNC_V1_H0
#define VHSYNC  SYNC_V1_H1

#define HSTX_CMD_RAW        (0x0u << 12)
#define HSTX_CMD_RAW_REPEAT (0x1u << 12)
#define HSTX_CMD_TMDS       (0x2u << 12)
#define HSTX_CMD_NOP        (0xfu << 12)

/* A blank line ends in TAIL single raw symbols rather than all in one
 * repeat, so its transfer, like an active line's, only finishes as the
 * line itself is nearly done (the FIFO holds 8 words): the interrupt
 * then always has about a line in hand, even going from the last active
 * line to the first blank one. */
#define TAIL 16
#define BLANK_WORDS (7 + TAIL)
static uint32_t blank[BLANK_WORDS], blank_vsync[BLANK_WORDS];

static void blank_line(uint32_t *l, uint32_t idle, uint32_t pulse)
{
    *l++ = HSTX_CMD_RAW_REPEAT | H_FRONT;
    *l++ = idle;
    *l++ = HSTX_CMD_RAW_REPEAT | H_SYNC;
    *l++ = pulse;
    *l++ = HSTX_CMD_RAW_REPEAT | (H_BACK + H_ACTIVE - TAIL);
    *l++ = idle;
    *l++ = HSTX_CMD_RAW | TAIL;
    for (int i = 0; i < TAIL; i++)
        *l++ = idle;
}

/* An active line goes as one transfer from a line buffer: these sync
 * commands, then the line's pixels. */
static const uint32_t active_cmds[] = {
    HSTX_CMD_RAW_REPEAT | H_FRONT, NO_SYNC,
    HSTX_CMD_NOP,
    HSTX_CMD_RAW_REPEAT | H_SYNC, HSYNC,
    HSTX_CMD_NOP,
    HSTX_CMD_RAW_REPEAT | H_BACK, NO_SYNC,
    HSTX_CMD_TMDS | H_ACTIVE
};
#define NCMDS count_of(active_cmds)
#define LINE_WORDS (NCMDS + DVI_W / 4)

/* Two DMA channels, each chained to the other, send a whole scanline a
 * transfer, each finishing near its line's end, so each has a full line
 * (26 us) to be set up for the line after next.  Each has its own line
 * buffer. */
static uint ch[2];
static uint32_t linebuf[2][LINE_WORDS];
static dvi_line_fn line_fn;
static uint next;                     /* the channel that finishes next */
static uint v_line;                   /* the line after the two queued */
static volatile uint32_t frames, restarts;
static volatile bool broken, restart_asked;

/* set channel i up to send line v (not started: the other one starts it) */
static void __not_in_flash_func(aim)(uint i, uint v)
{
    dma_channel_hw_t *c = &dma_hw->ch[ch[i]];
    if (v >= V_FRONT && v < V_FRONT + V_SYNC) {
        c->read_addr = (uintptr_t)blank_vsync;
        c->transfer_count = BLANK_WORDS;
    } else if (v < V_FRONT + V_SYNC + V_BACK) {
        c->read_addr = (uintptr_t)blank;
        c->transfer_count = BLANK_WORDS;
    } else {
        line_fn(v - (V_TOTAL - V_ACTIVE), &linebuf[i][NCMDS]);
        c->read_addr = (uintptr_t)linebuf[i];
        c->transfer_count = LINE_WORDS;
    }
}

static void __not_in_flash_func(dma_irq)(void)
{
    uint i = next;
    dma_hw->ints1 = 1u << ch[i];
    /* still busy means the other channel finished and restarted this one
     * before it was set up: the picture's out of step; core 1's loop
     * starts it again */
    if (broken || (dma_hw->ch[ch[i]].ctrl_trig & DMA_CH0_CTRL_TRIG_BUSY_BITS)) {
        broken = true;
        return;
    }
    aim(i, v_line);
    next = i ^ 1;
    if (++v_line == V_TOTAL) {
        v_line = 0;
        frames++;
    }
}

uint32_t dvi_frames(void)
{
    return frames;
}

uint32_t dvi_restarts(void)
{
    return restarts;
}

/* on core 1 */
static void stream_start(void)
{
    reset_block_num(RESET_HSTX);
    unreset_block_num_wait_blocking(RESET_HSTX);

    /* RGB332 through the TMDS encoder: red 3 bits, green 3, blue 2 */
    hstx_ctrl_hw->expand_tmds =
        2  << HSTX_CTRL_EXPAND_TMDS_L2_NBITS_LSB |
        0  << HSTX_CTRL_EXPAND_TMDS_L2_ROT_LSB   |
        2  << HSTX_CTRL_EXPAND_TMDS_L1_NBITS_LSB |
        29 << HSTX_CTRL_EXPAND_TMDS_L1_ROT_LSB   |
        1  << HSTX_CTRL_EXPAND_TMDS_L0_NBITS_LSB |
        26 << HSTX_CTRL_EXPAND_TMDS_L0_ROT_LSB;
    /* pixels come four to a word; a raw (sync) word is one symbol each */
    hstx_ctrl_hw->expand_shift =
        4 << HSTX_CTRL_EXPAND_SHIFT_ENC_N_SHIFTS_LSB |
        8 << HSTX_CTRL_EXPAND_SHIFT_ENC_SHIFT_LSB |
        1 << HSTX_CTRL_EXPAND_SHIFT_RAW_N_SHIFTS_LSB |
        0 << HSTX_CTRL_EXPAND_SHIFT_RAW_SHIFT_LSB;
    /* a TMDS clock every 5 HSTX clocks, 2 bits out each */
    hstx_ctrl_hw->csr = 0;
    hstx_ctrl_hw->csr =
        HSTX_CTRL_CSR_EXPAND_EN_BITS |
        5u << HSTX_CTRL_CSR_CLKDIV_LSB |
        5u << HSTX_CTRL_CSR_N_SHIFTS_LSB |
        2u << HSTX_CTRL_CSR_SHIFT_LSB |
        HSTX_CTRL_CSR_EN_BITS;

    /* HSTX output n is GPIO 12+n:
     *   GP12 D0+  GP13 D0-   GP14 CK+  GP15 CK-
     *   GP16 D2+  GP17 D2-   GP18 D1+  GP19 D1-  */
    hstx_ctrl_hw->bit[2] = HSTX_CTRL_BIT0_CLK_BITS;
    hstx_ctrl_hw->bit[3] = HSTX_CTRL_BIT0_CLK_BITS | HSTX_CTRL_BIT0_INV_BITS;
    static const int lane_to_bit[3] = {0, 6, 4};
    for (uint lane = 0; lane < 3; lane++) {
        int bit = lane_to_bit[lane];
        uint32_t sel = (lane * 10) << HSTX_CTRL_BIT0_SEL_P_LSB |
                       (lane * 10 + 1) << HSTX_CTRL_BIT0_SEL_N_LSB;
        hstx_ctrl_hw->bit[bit] = sel;
        hstx_ctrl_hw->bit[bit + 1] = sel | HSTX_CTRL_BIT0_INV_BITS;
    }

    for (uint i = 0; i < 2; i++) {
        memcpy(linebuf[i], active_cmds, sizeof active_cmds);
        dma_channel_config c = dma_channel_get_default_config(ch[i]);
        channel_config_set_chain_to(&c, ch[i ^ 1]);
        channel_config_set_dreq(&c, DREQ_HSTX);
        dma_channel_configure(ch[i], &c, &hstx_fifo_hw->fifo, blank,
                              BLANK_WORDS, false);
    }
    /* lines 0 and 1 are blank; the interrupts then go 2, 3, ... */
    next = 0;
    v_line = 2;
    broken = false;
    dma_hw->ints1 = (1u << ch[0]) | (1u << ch[1]);
    dma_hw->inte1 |= (1u << ch[0]) | (1u << ch[1]);
    irq_set_enabled(DMA_IRQ_1, true);
    dma_channel_start(ch[0]);
}

/* on core 1 */
static void stream_stop(void)
{
    irq_set_enabled(DMA_IRQ_1, false);
    for (uint i = 0; i < 2; i++) {
        /* unchain first, or aborting one can start the other */
        dma_channel_hw_t *c = &dma_hw->ch[ch[i]];
        c->al1_ctrl = (c->al1_ctrl & ~DMA_CH0_CTRL_TRIG_CHAIN_TO_BITS)
                      | (ch[i] << DMA_CH0_CTRL_TRIG_CHAIN_TO_LSB);
    }
    dma_channel_abort(ch[0]);
    dma_channel_abort(ch[1]);
    dma_hw->ints1 = (1u << ch[0]) | (1u << ch[1]);
}

/* Core 1 only sends the picture: the interrupt does the work, and this
 * loop wakes after each one to see whether to start again. */
static void __not_in_flash_func(core1_main)(void)
{
    irq_set_exclusive_handler(DMA_IRQ_1, dma_irq);
    irq_set_priority(DMA_IRQ_1, 0);
    stream_start();
    for (;;) {
        __wfe();
        if (broken || restart_asked) {
            stream_stop();
            stream_start();
            restart_asked = false;
            restarts++;
        }
    }
}

void dvi_start(dvi_line_fn line)
{
    line_fn = line;
    /* 200 MHz is within the RP2350's rating; a little more voltage than
     * the 1.10 V default for margin */
    vreg_set_voltage(VREG_VOLTAGE_1_15);
    sleep_ms(2);
    set_sys_clock_khz(CLOCK_KHZ, true);
    clock_configure_undivided(clk_hstx, 0,
                              CLOCKS_CLK_HSTX_CTRL_AUXSRC_VALUE_CLK_SYS,
                              clock_get_hz(clk_sys));
    for (uint pin = 12; pin <= 19; pin++)
        gpio_set_function(pin, GPIO_FUNC_HSTX);
    blank_line(blank, NO_SYNC, HSYNC);
    blank_line(blank_vsync, VSYNC, VHSYNC);

    ch[0] = dma_claim_unused_channel(true);
    ch[1] = dma_claim_unused_channel(true);
    /* DMA first, then core 1 (making pictures), then core 0 */
    bus_ctrl_hw->priority = BUSCTRL_BUS_PRIORITY_DMA_W_BITS |
                            BUSCTRL_BUS_PRIORITY_DMA_R_BITS |
                            BUSCTRL_BUS_PRIORITY_PROC1_BITS;
    multicore_launch_core1(core1_main);
}

bool dvi_check(void)
{
    static uint32_t last_frames, last_us, seen;
    static bool primed;
    uint32_t now = time_us_32(), f = frames;
    if (!primed) {
        primed = true;
        last_us = now;
    }
    if (f != last_frames) {
        last_frames = f;
        last_us = now;
    } else if (now - last_us > 100000 && !restart_asked) {
        restart_asked = true;           /* stopped: tell core 1 */
        __sev();
        last_us = now;
    }
    if (restarts == seen)
        return false;
    seen = restarts;
    return true;
}
