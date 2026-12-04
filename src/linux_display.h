/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The screen on Linux: DRM (the kernel's display driver, which knows the
 * monitor's modes and can change them) or, failing that, /dev/fb0. */
#ifndef KIOSK_LINUX_DISPLAY_H
#define KIOSK_LINUX_DISPLAY_H

#include <stddef.h>
#include <stdint.h>

#include "render.h"

#define DISP_MODES 32

typedef struct {
    int w, h, hz;
    int preferred;                  /* the monitor's own choice */
    char name[24];                  /* "1280x720@60" */
} disp_mode_t;

typedef struct {
    int drm;                        /* 1 DRM, 0 framebuffer */
    int fd;
    int w, h;
    uint8_t *map;
    size_t maplen;
    int pitch, bpp, bgr;
    size_t offset;                  /* framebuffer: the visible part */
    /* DRM */
    uint32_t conn_id, crtc_id, fb_id, handle;
    int dirtyfb;                    /* the driver wants DIRTYFB calls */
    disp_mode_t modes[DISP_MODES];
    unsigned char raw[DISP_MODES][68];  /* struct drm_mode_modeinfo */
    int nmodes, cur;                /* cur: index in modes, -1 unknown */
} disp_t;

/* want: "" for the monitor's choice, else "WxH@HZ" or "WxH".  Returns 0,
 * or -1 with nothing usable (messages on stderr). */
int disp_open(disp_t *d, const char *want);
/* The mode index for a name ("" = the monitor's choice), -1 if none. */
int disp_find(const disp_t *d, const char *want);
/* Change to modes[i] (DRM only); 0 or -1. */
int disp_set(disp_t *d, int i);
/* Copy pixel rows y0..y1-1 of the drawing to the screen. */
void disp_show(disp_t *d, const fb_t *src, int y0, int y1);
void disp_close(disp_t *d);

#endif
