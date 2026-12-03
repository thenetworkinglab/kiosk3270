/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef KIOSK_CHARSET_H
#define KIOSK_CHARSET_H

#include <stdint.h>

extern const uint16_t ebcdic037[256];      /* EBCDIC 037 -> Unicode */
extern const uint16_t ge310[256];          /* GE (code page 310) -> Unicode */
extern const uint8_t ascii_to_ebcdic[128];

#endif
