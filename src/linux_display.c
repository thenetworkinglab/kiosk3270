/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#if defined(__has_include)
#if __has_include(<drm/drm_mode.h>)
#include <drm/drm.h>
#include <drm/drm_mode.h>
#define HAVE_DRM 1
#endif
#endif

#include "linux_display.h"

static void name_mode(disp_mode_t *m)
{
    if (m->hz)
        snprintf(m->name, sizeof m->name, "%dx%d@%d", m->w, m->h, m->hz);
    else
        snprintf(m->name, sizeof m->name, "%dx%d", m->w, m->h);
}

int disp_find(const disp_t *d, const char *want)
{
    int w = 0, h = 0, hz = 0;
    if (!want[0] || sscanf(want, "%dx%d@%d", &w, &h, &hz) < 2) {
        for (int i = 0; i < d->nmodes; i++)
            if (d->modes[i].preferred)
                return i;
        return d->nmodes ? 0 : -1;
    }
    int best = -1;
    for (int i = 0; i < d->nmodes; i++) {
        const disp_mode_t *m = &d->modes[i];
        if (m->w != w || m->h != h || (hz && m->hz != hz))
            continue;
        /* any refresh: 60 Hz if there is one, else the first */
        if (best < 0 || (m->hz == 60 && d->modes[best].hz != 60))
            best = i;
    }
    return best;
}

/* -- DRM ------------------------------------------------------------------------- */
#ifdef HAVE_DRM
_Static_assert(sizeof(struct drm_mode_modeinfo) == 68, "modeinfo size");

#define U64(p) ((uint64_t)(uintptr_t)(p))

static void drop_buffer(int fd, uint32_t fb_id, uint32_t handle, void *map,
                        size_t len)
{
    if (map && map != MAP_FAILED)
        munmap(map, len);
    if (fb_id)
        ioctl(fd, DRM_IOCTL_MODE_RMFB, &fb_id);
    if (handle) {
        struct drm_mode_destroy_dumb dd = {0};
        dd.handle = handle;
        ioctl(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dd);
    }
}

static int drm_set(disp_t *d, int i)
{
    const disp_mode_t *m = &d->modes[i];
    struct drm_mode_create_dumb cd = {0};
    cd.width = (uint32_t)m->w;
    cd.height = (uint32_t)m->h;
    cd.bpp = 32;
    if (ioctl(d->fd, DRM_IOCTL_MODE_CREATE_DUMB, &cd) < 0) {
        perror("kiosk3270: DRM buffer");
        return -1;
    }
    struct drm_mode_fb_cmd fc = {0};
    fc.width = cd.width;
    fc.height = cd.height;
    fc.pitch = cd.pitch;
    fc.bpp = 32;
    fc.depth = 24;
    fc.handle = cd.handle;
    struct drm_mode_map_dumb md = {0};
    md.handle = cd.handle;
    void *map = MAP_FAILED;
    if (ioctl(d->fd, DRM_IOCTL_MODE_ADDFB, &fc) < 0
            || ioctl(d->fd, DRM_IOCTL_MODE_MAP_DUMB, &md) < 0
            || (map = mmap(NULL, (size_t)cd.size, PROT_READ | PROT_WRITE,
                           MAP_SHARED, d->fd, (off_t)md.offset)) == MAP_FAILED) {
        perror("kiosk3270: DRM framebuffer");
        drop_buffer(d->fd, fc.fb_id, cd.handle, map, (size_t)cd.size);
        return -1;
    }
    memset(map, 0, (size_t)cd.size);
    struct drm_mode_crtc cr = {0};
    cr.crtc_id = d->crtc_id;
    cr.fb_id = fc.fb_id;
    cr.set_connectors_ptr = U64(&d->conn_id);
    cr.count_connectors = 1;
    memcpy(&cr.mode, d->raw[i], sizeof cr.mode);
    cr.mode_valid = 1;
    if (ioctl(d->fd, DRM_IOCTL_MODE_SETCRTC, &cr) < 0) {
        fprintf(stderr, "kiosk3270: can't show %s: %s\n", m->name,
                strerror(errno));
        drop_buffer(d->fd, fc.fb_id, cd.handle, map, (size_t)cd.size);
        return -1;
    }
    drop_buffer(d->fd, d->fb_id, d->handle, d->map, d->maplen);
    d->fb_id = fc.fb_id;
    d->handle = cd.handle;
    d->map = map;
    d->maplen = (size_t)cd.size;
    d->pitch = (int)cd.pitch;
    d->w = m->w;
    d->h = m->h;
    d->bpp = 32;
    d->cur = i;
    d->dirtyfb = 1;
    fprintf(stderr, "kiosk3270: showing %s\n", m->name);
    return 0;
}

static int by_size(const void *a, const void *b)
{
    const disp_mode_t *x = a, *y = b;
    long ax = (long)x->w * x->h, ay = (long)y->w * y->h;
    if (ax != ay)
        return ax < ay ? 1 : -1;
    if (x->w != y->w)
        return x->w < y->w ? 1 : -1;
    return y->hz - x->hz;
}

/* the connected monitor on this card, its modes and a CRTC for it */
static int drm_try(disp_t *d, const char *want)
{
    struct drm_mode_card_res res = {0};
    uint32_t conns[32], crtcs[32];
    if (ioctl(d->fd, DRM_IOCTL_MODE_GETRESOURCES, &res) < 0
            || !res.count_connectors || !res.count_crtcs)
        return -1;
    uint32_t nconn = res.count_connectors < 32 ? res.count_connectors : 32;
    uint32_t ncrtc = res.count_crtcs < 32 ? res.count_crtcs : 32;
    memset(&res, 0, sizeof res);
    res.count_connectors = nconn;
    res.connector_id_ptr = U64(conns);
    res.count_crtcs = ncrtc;
    res.crtc_id_ptr = U64(crtcs);
    if (ioctl(d->fd, DRM_IOCTL_MODE_GETRESOURCES, &res) < 0)
        return -1;
    for (uint32_t c = 0; c < nconn; c++) {
        struct drm_mode_get_connector gc = {0};
        gc.connector_id = conns[c];
        if (ioctl(d->fd, DRM_IOCTL_MODE_GETCONNECTOR, &gc) < 0
                || gc.connection != 1 || !gc.count_modes
                || !gc.count_encoders)
            continue;
        uint32_t nm = gc.count_modes, ne = gc.count_encoders;
        struct drm_mode_modeinfo *mi = calloc(nm, sizeof *mi);
        uint32_t *ce = calloc(ne, sizeof *ce);
        if (!mi || !ce) {
            free(mi);
            free(ce);
            return -1;
        }
        memset(&gc, 0, sizeof gc);
        gc.connector_id = conns[c];
        gc.count_modes = nm;
        gc.modes_ptr = U64(mi);
        gc.count_encoders = ne;
        gc.encoders_ptr = U64(ce);
        if (ioctl(d->fd, DRM_IOCTL_MODE_GETCONNECTOR, &gc) < 0
                || gc.count_modes > nm) {
            free(mi);
            free(ce);
            continue;
        }
        /* a CRTC: the encoder's own, or the first it can use */
        uint32_t crtc = 0;
        for (uint32_t k = 0; k < gc.count_encoders && !crtc; k++) {
            struct drm_mode_get_encoder ge = {0};
            ge.encoder_id = gc.encoder_id && !k ? gc.encoder_id : ce[k];
            if (ioctl(d->fd, DRM_IOCTL_MODE_GETENCODER, &ge) < 0)
                continue;
            crtc = ge.crtc_id;
            for (uint32_t j = 0; j < ncrtc && !crtc; j++)
                if (ge.possible_crtcs & (1u << j))
                    crtc = crtcs[j];
        }
        /* the modes, progressive ones only, each size and rate once */
        d->nmodes = 0;
        for (uint32_t k = 0; k < gc.count_modes && d->nmodes < DISP_MODES;
             k++) {
            const struct drm_mode_modeinfo *x = &mi[k];
            if (x->flags & (DRM_MODE_FLAG_INTERLACE | DRM_MODE_FLAG_DBLSCAN))
                continue;
            disp_mode_t m = {x->hdisplay, x->vdisplay, (int)x->vrefresh,
                             !!(x->type & DRM_MODE_TYPE_PREFERRED), ""};
            name_mode(&m);
            int dup = -1;
            for (int j = 0; j < d->nmodes; j++)
                if (!strcmp(d->modes[j].name, m.name))
                    dup = j;
            if (dup >= 0) {
                d->modes[dup].preferred |= m.preferred;
                continue;
            }
            d->modes[d->nmodes] = m;
            memcpy(d->raw[d->nmodes], x, sizeof *x);
            d->nmodes++;
        }
        free(mi);
        free(ce);
        if (!crtc || !d->nmodes)
            continue;
        /* sort biggest first, keeping each raw mode with its entry */
        disp_mode_t sorted[DISP_MODES];
        unsigned char raw[DISP_MODES][68];
        memcpy(sorted, d->modes, sizeof sorted);
        qsort(sorted, (size_t)d->nmodes, sizeof *sorted, by_size);
        for (int j = 0; j < d->nmodes; j++)
            for (int k = 0; k < d->nmodes; k++)
                if (!strcmp(sorted[j].name, d->modes[k].name))
                    memcpy(raw[j], d->raw[k], 68);
        memcpy(d->modes, sorted, sizeof sorted);
        memcpy(d->raw, raw, sizeof raw);
        d->conn_id = conns[c];
        d->crtc_id = crtc;
        d->drm = 1;
        d->cur = -1;
        int pick = disp_find(d, want);
        if (pick < 0) {
            fprintf(stderr, "kiosk3270: the monitor has no %s mode; using "
                    "its own choice\n", want);
            pick = disp_find(d, "");
        }
        if (drm_set(d, pick) == 0)
            return 0;
        if (pick != disp_find(d, "") && drm_set(d, disp_find(d, "")) == 0)
            return 0;
        d->drm = 0;
    }
    return -1;
}

static int drm_open(disp_t *d, const char *want)
{
    for (int n = 0; n < 4; n++) {
        char path[32];
        snprintf(path, sizeof path, "/dev/dri/card%d", n);
        d->fd = open(path, O_RDWR | O_CLOEXEC);
        if (d->fd < 0)
            continue;
        if (drm_try(d, want) == 0) {
            fprintf(stderr, "kiosk3270: %s, %d modes\n", path, d->nmodes);
            return 0;
        }
        close(d->fd);
        d->fd = -1;
    }
    return -1;
}
#endif

/* -- the framebuffer ----------------------------------------------------------------- */
static int fb_open(disp_t *d)
{
    struct fb_var_screeninfo var;
    struct fb_fix_screeninfo fix;
    d->fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
    if (d->fd < 0) {
        perror("kiosk3270: /dev/fb0");
        return -1;
    }
    if (ioctl(d->fd, FBIOGET_VSCREENINFO, &var) < 0
            || ioctl(d->fd, FBIOGET_FSCREENINFO, &fix) < 0) {
        perror("kiosk3270: /dev/fb0");
        return -1;
    }
    if (var.bits_per_pixel != 32 && var.bits_per_pixel != 16) {
        var.bits_per_pixel = 32;            /* ask for 32 bits */
        ioctl(d->fd, FBIOPUT_VSCREENINFO, &var);
        ioctl(d->fd, FBIOGET_VSCREENINFO, &var);
        ioctl(d->fd, FBIOGET_FSCREENINFO, &fix);
    }
    d->w = (int)var.xres;
    d->h = (int)var.yres;
    d->bpp = (int)var.bits_per_pixel;
    d->bgr = d->bpp == 32 && var.red.offset != 16;
    d->pitch = (int)fix.line_length;
    d->offset = (size_t)var.yoffset * fix.line_length
                + (size_t)var.xoffset * var.bits_per_pixel / 8;
    d->maplen = (size_t)fix.smem_len;
    d->map = mmap(NULL, d->maplen, PROT_READ | PROT_WRITE, MAP_SHARED, d->fd,
                  0);
    if (d->map == MAP_FAILED) {
        perror("kiosk3270: /dev/fb0");
        return -1;
    }
    d->nmodes = 1;
    d->cur = 0;
    d->modes[0] = (disp_mode_t){d->w, d->h, 0, 1, ""};
    name_mode(&d->modes[0]);
    return 0;
}

int disp_open(disp_t *d, const char *want)
{
    memset(d, 0, sizeof *d);
    d->fd = -1;
#ifdef HAVE_DRM
    if (drm_open(d, want) == 0)
        return 0;
    fprintf(stderr, "kiosk3270: no DRM display; using /dev/fb0\n");
#else
    (void)want;
#endif
    return fb_open(d);
}

int disp_set(disp_t *d, int i)
{
#ifdef HAVE_DRM
    if (d->drm && i >= 0 && i < d->nmodes)
        return i == d->cur ? 0 : drm_set(d, i);
#endif
    (void)d;
    (void)i;
    return -1;
}

void disp_show(disp_t *d, const fb_t *src, int y0, int y1)
{
    if (y1 > d->h)
        y1 = d->h;
    int w = src->w < d->w ? src->w : d->w;
    for (int y = y0; y < y1 && y < src->h; y++) {
        const uint32_t *s = src->pix + (size_t)y * src->stride;
        uint8_t *o = d->map + d->offset + (size_t)y * d->pitch;
        if (d->bpp == 32 && !d->bgr) {
            memcpy(o, s, (size_t)w * 4);    /* XRGB8888 */
        } else if (d->bpp == 32) {
            uint32_t *o32 = (uint32_t *)o;
            for (int x = 0; x < w; x++) {
                uint32_t v = s[x];
                o32[x] = (v & 0x00FF00) | ((v >> 16) & 0xFF)
                         | ((v & 0xFF) << 16);
            }
        } else {
            uint16_t *o16 = (uint16_t *)o;
            for (int x = 0; x < w; x++) {
                uint32_t v = s[x];
                o16[x] = (uint16_t)(((v >> 8) & 0xF800) | ((v >> 5) & 0x07E0)
                                    | ((v >> 3) & 0x001F));
            }
        }
    }
#ifdef HAVE_DRM
    if (d->drm && d->dirtyfb && y1 > y0) {
        struct drm_mode_fb_dirty_cmd dc = {0};
        dc.fb_id = d->fb_id;
        if (ioctl(d->fd, DRM_IOCTL_MODE_DIRTYFB, &dc) < 0)
            d->dirtyfb = 0;                 /* not needed by this driver */
    }
#endif
}

void disp_close(disp_t *d)
{
    if (!d->drm && d->map && d->map != MAP_FAILED)
        munmap(d->map, d->maplen);
    if (d->fd >= 0)
        close(d->fd);                       /* DRM: the console comes back */
    d->fd = -1;
}
