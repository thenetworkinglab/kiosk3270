/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The TN3270 screen, or a message, on the text screen (textmode.h). */
#ifndef KIOSK_SCREEN_TN_H
#define KIOSK_SCREEN_TN_H

#include "tn3270.h"

/* Draw t's screen, centred if it's smaller than 80x32.  g is room for
 * TN_MAX_CELLS glyphs to work in. */
void screen_tn(const tn_t *t, tn_glyph_t *g);

/* A box of n lines of ASCII (the first in yellow) on a blank screen;
 * seed picks where, so it can move about and not burn in. */
void screen_status(const char *const *lines, int n, unsigned seed);

#endif
