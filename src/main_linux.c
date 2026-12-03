/* SPDX-License-Identifier: GPL-3.0-or-later */
/* kiosk3270 for Linux (Raspberry Pi OS Lite): a TN3270 screen drawn
 * straight to the framebuffer at the monitor's own resolution, with no
 * desktop.  Settings come from a small text file (see kiosk3270.conf);
 * it connects, logs on, shows the host's screen, and reconnects if the
 * host goes away. */
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/kd.h>
#include <netdb.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "charset.h"
#include "render.h"
#include "tn3270.h"

#define DEFAULT_CONF "/boot/firmware/kiosk3270.conf"

typedef struct {
    char host[128], port[16], ttype[32], logon[96];
    int cols, rows;                 /* 0 = fit the display */
    int retry;                      /* seconds between connection tries */
} conf_t;

static tn_t tn;
static render_t rd;
static volatile sig_atomic_t stopping;
static int tty = -1;

static void on_signal(int s) { (void)s; stopping = 1; }

static void trim(char *s)
{
    char *e = s + strlen(s);
    while (e > s && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' '
                     || e[-1] == '\t'))
        *--e = 0;
}

static void load_conf(const char *path, conf_t *c)
{
    memset(c, 0, sizeof *c);
    strcpy(c->port, "23");
    strcpy(c->ttype, "IBM-DYNAMIC");
    c->retry = 10;
    FILE *f = fopen(path, "r");
    if (!f) {
        fprintf(stderr, "kiosk3270: %s: %s\n", path, strerror(errno));
        return;
    }
    char line[256];
    while (fgets(line, sizeof line, f)) {
        trim(line);
        char *p = line;
        while (*p == ' ' || *p == '\t')
            p++;
        if (!*p || *p == '#')
            continue;
        char *eq = strchr(p, '=');
        if (!eq)
            continue;
        *eq = 0;
        char *k = p, *v = eq + 1;
        trim(k);
        while (*v == ' ' || *v == '\t')
            v++;
        if (!strcmp(k, "host"))
            snprintf(c->host, sizeof c->host, "%s", v);
        else if (!strcmp(k, "port"))
            snprintf(c->port, sizeof c->port, "%s", v);
        else if (!strcmp(k, "terminal"))
            snprintf(c->ttype, sizeof c->ttype, "%s", v);
        else if (!strcmp(k, "logon"))
            snprintf(c->logon, sizeof c->logon, "%s", v);
        else if (!strcmp(k, "columns"))
            c->cols = atoi(v);
        else if (!strcmp(k, "rows"))
            c->rows = atoi(v);
        else if (!strcmp(k, "retry"))
            c->retry = atoi(v) > 0 ? atoi(v) : 10;
    }
    fclose(f);
}

/* -- the framebuffer ---------------------------------------------------------- */
typedef struct {
    int fd;
    uint8_t *map;
    size_t maplen;
    int w, h, bpp, line;            /* line: bytes per row */
    struct fb_var_screeninfo var;
} lfb_t;

static int fb_open(lfb_t *f, const char *dev)
{
    struct fb_fix_screeninfo fix;
    f->fd = open(dev, O_RDWR);
    if (f->fd < 0)
        return -1;
    if (ioctl(f->fd, FBIOGET_VSCREENINFO, &f->var) < 0
            || ioctl(f->fd, FBIOGET_FSCREENINFO, &fix) < 0)
        return -1;
    if (f->var.bits_per_pixel != 32 && f->var.bits_per_pixel != 16) {
        f->var.bits_per_pixel = 32;            /* ask for 32 bits */
        ioctl(f->fd, FBIOPUT_VSCREENINFO, &f->var);
        ioctl(f->fd, FBIOGET_VSCREENINFO, &f->var);
        ioctl(f->fd, FBIOGET_FSCREENINFO, &fix);
    }
    f->w = (int)f->var.xres;
    f->h = (int)f->var.yres;
    f->bpp = (int)f->var.bits_per_pixel;
    f->line = (int)fix.line_length;
    f->maplen = (size_t)fix.smem_len;
    f->map = mmap(NULL, f->maplen, PROT_READ | PROT_WRITE, MAP_SHARED,
                  f->fd, 0);
    return f->map == MAP_FAILED ? -1 : 0;
}

/* copy rows y0..y1-1 of the drawing to the screen */
static void fb_show(const lfb_t *f, const fb_t *d, int y0, int y1)
{
    for (int y = y0; y < y1; y++) {
        const uint32_t *s = d->pix + (size_t)y * d->stride;
        uint8_t *o = f->map + (size_t)y * f->line
                     + (size_t)f->var.xoffset * f->bpp / 8
                     + (size_t)f->var.yoffset * f->line;
        if (f->bpp == 32 && f->var.red.offset == 16) {
            memcpy(o, s, (size_t)f->w * 4);
        } else if (f->bpp == 32) {                 /* blue and red swapped */
            uint32_t *o32 = (uint32_t *)o;
            for (int x = 0; x < f->w; x++) {
                uint32_t v = s[x];
                o32[x] = (v & 0x00FF00) | ((v >> 16) & 0xFF)
                         | ((v & 0xFF) << 16);
            }
        } else {
            uint16_t *o16 = (uint16_t *)o;
            for (int x = 0; x < f->w; x++) {
                uint32_t v = s[x];
                o16[x] = (uint16_t)(((v >> 8) & 0xF800) | ((v >> 5) & 0x07E0)
                                    | ((v >> 3) & 0x001F));
            }
        }
    }
}

/* -- messages of our own, drawn as a 3270 screen ------------------------------- */
static void message(const char *line1, const char *line2)
{
    tn.rows = tn.alt_rows;
    tn.cols = tn.alt_cols;
    memset(tn.buf, 0, sizeof(tn_cell_t) * (size_t)(tn.rows * tn.cols));
    const char *lines[2] = {line1, line2};
    for (int k = 0; k < 2; k++) {
        if (!lines[k])
            continue;
        int n = (int)strlen(lines[k]);
        if (n > tn.cols - 4)
            n = tn.cols - 4;
        int at = (tn.rows / 2 - 1 + k * 2) * tn.cols + (tn.cols - n) / 2;
        for (int i = 0; i < n; i++) {
            unsigned char c = (unsigned char)lines[k][i];
            tn.buf[at + i].ch = c < 0x80 ? ascii_to_ebcdic[c] : 0x40;
            tn.buf[at + i].fg = k ? TN_TURQUOISE : TN_YELLOW;
        }
    }
    tn.version++;
}

/* -- the connection -------------------------------------------------------------- */
static void sock_send(void *ctx, const uint8_t *d, size_t n)
{
    int fd = *(int *)ctx;
    while (n) {
        ssize_t k = send(fd, d, n, MSG_NOSIGNAL);
        if (k <= 0)
            return;
        d += k;
        n -= (size_t)k;
    }
}

static int dial(const char *host, const char *port)
{
    struct addrinfo hints = {0}, *res;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, port, &hints, &res) != 0)
        return -1;
    int fd = -1;
    for (struct addrinfo *a = res; a; a = a->ai_next) {
        fd = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (fd >= 0 && connect(fd, a->ai_addr, a->ai_addrlen) == 0)
            break;
        if (fd >= 0)
            close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    return fd;
}

static void restore_console(void)
{
    if (tty >= 0) {
        ioctl(tty, KDSETMODE, KD_TEXT);
        close(tty);
        tty = -1;
    }
}

int main(int argc, char **argv)
{
    const char *conf_path = argc > 1 ? argv[1] : DEFAULT_CONF;
    conf_t cf;
    load_conf(conf_path, &cf);

    lfb_t lf = {0};
    if (fb_open(&lf, "/dev/fb0") < 0) {
        perror("kiosk3270: /dev/fb0");
        return 1;
    }
    /* stop the text console drawing over us (and its cursor) */
    tty = open("/dev/tty1", O_RDWR);
    if (tty >= 0)
        ioctl(tty, KDSETMODE, KD_GRAPHICS);
    atexit(restore_console);
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGPIPE, SIG_IGN);

    int cols = cf.cols ? cf.cols
                       : (lf.w * 3 >= lf.h * 4 + lf.h / 2 ? 132 : 80);
    int rows = cf.rows;
    if (!rows)
        render_fit(lf.w, lf.h, cols, &rows);
    fprintf(stderr, "kiosk3270: %dx%d display, %d bits: %d rows x %d "
            "columns; host %s port %s\n", lf.w, lf.h, lf.bpp, rows, cols,
            cf.host[0] ? cf.host : "(none)", cf.port);

    fb_t draw = {calloc((size_t)lf.w * lf.h, 4), lf.w, lf.h, lf.w};
    int fd = -1;
    unsigned shown = ~0u;
    char where[200];
    snprintf(where, sizeof where, "%s port %s", cf.host, cf.port);
    tn_init(&tn, cf.ttype, rows, cols, sock_send, &fd);

    while (!stopping) {
        if (fd < 0) {
            if (!cf.host[0]) {
                message("kiosk3270: no host set", conf_path);
            } else {
                message("Connecting to", where);
                render_screen(&rd, &draw, &tn, 1);
                fb_show(&lf, &draw, 0, lf.h);
                fd = dial(cf.host, cf.port);
                if (fd >= 0) {
                    tn_init(&tn, cf.ttype, rows, cols, sock_send, &fd);
                    tn_set_logon(&tn, cf.logon);
                    shown = ~0u;
                    fprintf(stderr, "kiosk3270: connected to %s\n", where);
                    continue;
                }
                message("Can't reach", where);
            }
            render_screen(&rd, &draw, &tn, 1);
            fb_show(&lf, &draw, 0, lf.h);
            for (int i = 0; i < cf.retry * 10 && !stopping; i++)
                usleep(100000);
            continue;
        }
        struct pollfd p = {fd, POLLIN, 0};
        int r = poll(&p, 1, 250);
        if (r > 0) {
            uint8_t buf[16384];
            ssize_t k = recv(fd, buf, sizeof buf, 0);
            if (k <= 0) {
                close(fd);
                fd = -1;
                fprintf(stderr, "kiosk3270: connection closed\n");
                message("The host closed the connection", where);
                render_screen(&rd, &draw, &tn, 1);
                fb_show(&lf, &draw, 0, lf.h);
                for (int i = 0; i < 30 && !stopping; i++)
                    usleep(100000);
                continue;
            }
            tn_input(&tn, buf, (size_t)k);
        }
        if (tn.version != shown) {
            shown = tn.version;
            if (render_screen(&rd, &draw, &tn, 0))
                fb_show(&lf, &draw, 0, lf.h);
        }
    }
    if (fd >= 0)
        close(fd);
    return 0;
}
