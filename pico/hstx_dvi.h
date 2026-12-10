/* SPDX-License-Identifier: GPL-3.0-or-later */
/* 640x480 60 Hz DVI out of the RP2350's HSTX on GPIO 12-19 (the Pico
 * DVI Sock / PiCowbell HSTX DVI pinout), from an RGB332 frame buffer
 * that DMA reads a line at a time while the CPU draws into it. */
#ifndef KIOSK_HSTX_DVI_H
#define KIOSK_HSTX_DVI_H

#include <stdbool.h>
#include <stdint.h>

#define DVI_W 640
#define DVI_H 480

extern uint8_t dvi_fb[DVI_W * DVI_H];      /* RRRGGGBB, one byte a pixel */

/* Sets the system clock to 126 MHz (the 252 Mbit/s that 640x480 60 Hz
 * needs, at two bits an HSTX clock), then starts sending dvi_fb. */
void dvi_start(void);

/* Frames sent so far. */
uint32_t dvi_frames(void);

/* Call often (every few ms): if the picture has stopped or slipped out
 * of step, starts it again (the monitor blanks for a moment) and returns
 * true.  dvi_restarts() counts these. */
bool dvi_check(void);
uint32_t dvi_restarts(void);

static inline uint8_t dvi_rgb(uint32_t xrgb)
{
    return (uint8_t)(((xrgb >> 16) & 0xe0) | ((xrgb >> 11) & 0x1c)
                     | ((xrgb >> 6) & 0x03));
}

#endif
