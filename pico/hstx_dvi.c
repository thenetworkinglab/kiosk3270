/* SPDX-License-Identifier: GPL-3.0-or-later */
/* DVI on HSTX, after the dvi_out_hstx_encoder example in
 * raspberrypi/pico-examples: two DMA channels take turns feeding the
 * HSTX FIFO a scanline each (sync symbols as raw words, pixels through
 * HSTX's own TMDS encoder), and an interrupt aims the idle one at the
 * line after next. */
#include "hstx_dvi.h"

#include "hardware/clocks.h"
#include "hardware/dma.h"
#include "hardware/gpio.h"
#include "hardware/irq.h"
#include "hardware/structs/bus_ctrl.h"
#include "hardware/structs/hstx_ctrl.h"
#include "hardware/structs/hstx_fifo.h"
#include "pico/stdlib.h"

uint8_t __attribute__((aligned(4))) dvi_fb[DVI_W * DVI_H];

/* TMDS control symbols: blue lane carries hsync (bit 0), vsync (bit 1) */
#define TMDS_CTRL_00 0x354u
#define TMDS_CTRL_01 0x0abu
#define TMDS_CTRL_10 0x154u
#define TMDS_CTRL_11 0x2abu

#define SYNC_V0_H0 (TMDS_CTRL_00 | (TMDS_CTRL_00 << 10) | (TMDS_CTRL_00 << 20))
#define SYNC_V0_H1 (TMDS_CTRL_01 | (TMDS_CTRL_00 << 10) | (TMDS_CTRL_00 << 20))
#define SYNC_V1_H0 (TMDS_CTRL_10 | (TMDS_CTRL_00 << 10) | (TMDS_CTRL_00 << 20))
#define SYNC_V1_H1 (TMDS_CTRL_11 | (TMDS_CTRL_00 << 10) | (TMDS_CTRL_00 << 20))

/* 640x480 60 Hz, both syncs negative (active = the 0 symbols above) */
#define H_FRONT 16
#define H_SYNC  96
#define H_BACK  48
#define H_ACTIVE DVI_W
#define V_FRONT 10
#define V_SYNC  2
#define V_BACK  33
#define V_ACTIVE DVI_H
#define V_TOTAL (V_FRONT + V_SYNC + V_BACK + V_ACTIVE)

#define HSTX_CMD_RAW_REPEAT (0x1u << 12)
#define HSTX_CMD_TMDS       (0x2u << 12)
#define HSTX_CMD_NOP        (0xfu << 12)

static uint32_t vblank_vsync_off[] = {
    HSTX_CMD_RAW_REPEAT | H_FRONT, SYNC_V1_H1,
    HSTX_CMD_RAW_REPEAT | H_SYNC, SYNC_V1_H0,
    HSTX_CMD_RAW_REPEAT | (H_BACK + H_ACTIVE), SYNC_V1_H1,
    HSTX_CMD_NOP
};

static uint32_t vblank_vsync_on[] = {
    HSTX_CMD_RAW_REPEAT | H_FRONT, SYNC_V0_H1,
    HSTX_CMD_RAW_REPEAT | H_SYNC, SYNC_V0_H0,
    HSTX_CMD_RAW_REPEAT | (H_BACK + H_ACTIVE), SYNC_V0_H1,
    HSTX_CMD_NOP
};

static uint32_t vactive_line[] = {
    HSTX_CMD_RAW_REPEAT | H_FRONT, SYNC_V1_H1,
    HSTX_CMD_NOP,
    HSTX_CMD_RAW_REPEAT | H_SYNC, SYNC_V1_H0,
    HSTX_CMD_NOP,
    HSTX_CMD_RAW_REPEAT | H_BACK, SYNC_V1_H1,
    HSTX_CMD_TMDS | H_ACTIVE
};

static uint ch_ping, ch_pong;
static bool pong;
static uint v_line = 2;               /* the two channels start on 0, 1 */
static bool cmdlist_posted;
static volatile uint32_t frames;

static void __not_in_flash_func(dma_irq)(void)
{
    uint ch_num = pong ? ch_pong : ch_ping;
    dma_channel_hw_t *ch = &dma_hw->ch[ch_num];
    dma_hw->ints1 = 1u << ch_num;
    pong = !pong;

    if (v_line >= V_FRONT && v_line < V_FRONT + V_SYNC) {
        ch->read_addr = (uintptr_t)vblank_vsync_on;
        ch->transfer_count = count_of(vblank_vsync_on);
    } else if (v_line < V_FRONT + V_SYNC + V_BACK) {
        ch->read_addr = (uintptr_t)vblank_vsync_off;
        ch->transfer_count = count_of(vblank_vsync_off);
    } else if (!cmdlist_posted) {
        /* an active line goes as two transfers: the syncs, then pixels */
        ch->read_addr = (uintptr_t)vactive_line;
        ch->transfer_count = count_of(vactive_line);
        cmdlist_posted = true;
    } else {
        ch->read_addr = (uintptr_t)&dvi_fb[(v_line - (V_TOTAL - V_ACTIVE))
                                           * DVI_W];
        ch->transfer_count = DVI_W / sizeof(uint32_t);
        cmdlist_posted = false;
    }
    if (!cmdlist_posted) {
        v_line = (v_line + 1) % V_TOTAL;
        if (v_line == 0)
            frames++;
    }
}

uint32_t dvi_frames(void)
{
    return frames;
}

void dvi_start(void)
{
    /* 126 MHz: 1512 MHz VCO / 6 / 2.  HSTX runs off clk_sys. */
    set_sys_clock_khz(126000, true);
    clock_configure_undivided(clk_hstx, 0,
                              CLOCKS_CLK_HSTX_CTRL_AUXSRC_VALUE_CLK_SYS,
                              clock_get_hz(clk_sys));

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
    for (uint pin = 12; pin <= 19; pin++)
        gpio_set_function(pin, GPIO_FUNC_HSTX);

    /* two channels, each chained to the other */
    ch_ping = dma_claim_unused_channel(true);
    ch_pong = dma_claim_unused_channel(true);
    dma_channel_config c = dma_channel_get_default_config(ch_ping);
    channel_config_set_chain_to(&c, ch_pong);
    channel_config_set_dreq(&c, DREQ_HSTX);
    dma_channel_configure(ch_ping, &c, &hstx_fifo_hw->fifo,
                          vblank_vsync_off, count_of(vblank_vsync_off),
                          false);
    c = dma_channel_get_default_config(ch_pong);
    channel_config_set_chain_to(&c, ch_ping);
    channel_config_set_dreq(&c, DREQ_HSTX);
    dma_channel_configure(ch_pong, &c, &hstx_fifo_hw->fifo,
                          vblank_vsync_off, count_of(vblank_vsync_off),
                          false);

    dma_hw->ints1 = (1u << ch_ping) | (1u << ch_pong);
    dma_hw->inte1 |= (1u << ch_ping) | (1u << ch_pong);
    irq_set_exclusive_handler(DMA_IRQ_1, dma_irq);
    irq_set_priority(DMA_IRQ_1, 0);   /* nothing may make it late */
    irq_set_enabled(DMA_IRQ_1, true);

    bus_ctrl_hw->priority = BUSCTRL_BUS_PRIORITY_DMA_W_BITS |
                            BUSCTRL_BUS_PRIORITY_DMA_R_BITS;
    dma_channel_start(ch_ping);
}
