/* SPDX-License-Identifier: GPL-3.0-or-later */
/* 800x600 60 Hz DVI out of the RP2350's HSTX on GPIO 12-19 (the Pico
 * DVI Sock / PiCowbell HSTX DVI pinout).  There's no frame buffer: core
 * 1 asks for each scanline, as RGB332 pixels, just before it's sent. */
#ifndef KIOSK_HSTX_DVI_H
#define KIOSK_HSTX_DVI_H

#include <stdbool.h>
#include <stdint.h>

#define DVI_W 800
#define DVI_H 600

/* Fills dst with active line y's DVI_W pixels, one byte each (RRRGGGBB),
 * four to a word.  Called on core 1 with interrupts off and about 25 us
 * to spare, so it must be in RAM (__not_in_flash_func) and quick. */
typedef void (*dvi_line_fn)(unsigned y, uint32_t *dst);

/* Sets the system clock to 200 MHz (the 400 Mbit/s that 800x600 60 Hz
 * needs, at two bits an HSTX clock), then starts core 1 sending the
 * picture.  Call it before stdio_init_all and the Wi-Fi. */
void dvi_start(dvi_line_fn line);

/* Frames sent so far. */
uint32_t dvi_frames(void);

/* Call often (every few ms): if the picture has stopped or slipped out
 * of step, it's started again (the monitor blanks for a moment); returns
 * true when that has happened since the last call.  dvi_restarts()
 * counts them. */
bool dvi_check(void);
uint32_t dvi_restarts(void);

#endif
