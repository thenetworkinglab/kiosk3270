/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The text screen (textmode.h) out of a Pico W's GPIO 12-19 as DVI,
 * 640x480 60 Hz, using PicoDVI on core 1. */
#ifndef KIOSK_DVI_W_H
#define KIOSK_DVI_W_H

#include <stdint.h>

/* Raises the system clock to 252 MHz and starts core 1 sending the
 * screen.  Call tm_font_init first. */
void dvi_w_start(void);

/* Frames sent so far. */
uint32_t dvi_w_frames(void);

#endif
