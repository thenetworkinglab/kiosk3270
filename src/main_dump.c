/* SPDX-License-Identifier: GPL-3.0-or-later */
/* kiosk3270-dump: connect to a TN3270 host for a few seconds, then write
 * the screen as a PPM image (as the display would show it) and as text.
 * For trying the client on any computer before it goes on a Pi. */
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "render.h"
#include "tn3270.h"

static tn_t tn;
static render_t rd;

static void sock_send(void *ctx, const uint8_t *d, size_t n)
{
    int fd = *(int *)ctx;
    while (n) {
        ssize_t k = send(fd, d, n, 0);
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

static double now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

static void put_utf8(FILE *f, uint32_t c)
{
    if (c < 0x80) {
        fputc((int)c, f);
    } else if (c < 0x800) {
        fputc(0xC0 | (int)(c >> 6), f);
        fputc(0x80 | (int)(c & 0x3F), f);
    } else {
        fputc(0xE0 | (int)(c >> 12), f);
        fputc(0x80 | (int)((c >> 6) & 0x3F), f);
        fputc(0x80 | (int)(c & 0x3F), f);
    }
}

static void usage(void)
{
    fprintf(stderr,
        "usage: kiosk3270-dump [-s WxH] [-c COLS] [-g ROWSxCOLS] [-t TTYPE]\n"
        "                      [-l LOGON] [-w SECONDS] [-m 'LINE|LINE']\n"
        "                      [-o OUT.ppm] HOST PORT\n"
        "  -s  display resolution (default 1920x1080)\n"
        "  -c  columns; the rows are what fits (default 132, or 80 on 4:3)\n"
        "  -g  exact screen size instead\n"
        "  -t  terminal type (default IBM-DYNAMIC)\n"
        "  -l  text to log on with, e.g. 'LOGON APPLID(NEWS)'\n"
        "  -m  a message box over the screen, lines split by |\n");
    exit(2);
}

int main(int argc, char **argv)
{
    int w = 1920, h = 1080, cols = 0, rows = 0;
    double secs = 5;
    const char *ttype = "IBM-DYNAMIC", *logon = "", *outp = "screen.ppm";
    char *box = NULL;
    int c;
    while ((c = getopt(argc, argv, "s:c:g:t:l:w:o:m:")) != -1) {
        switch (c) {
        case 's': if (sscanf(optarg, "%dx%d", &w, &h) != 2) usage(); break;
        case 'c': cols = atoi(optarg); break;
        case 'g': if (sscanf(optarg, "%dx%d", &rows, &cols) != 2) usage();
                  break;
        case 't': ttype = optarg; break;
        case 'l': logon = optarg; break;
        case 'w': secs = atof(optarg); break;
        case 'o': outp = optarg; break;
        case 'm': box = optarg; break;
        default: usage();
        }
    }
    if (argc - optind != 2)
        usage();
    if (!cols)
        cols = (w * 3 >= h * 4 + h / 2) ? 132 : 80;
    if (!rows)
        render_fit(w, h, cols, &rows);
    fprintf(stderr, "%dx%d display: %d rows x %d columns\n", w, h, rows, cols);

    int fd = dial(argv[optind], argv[optind + 1]);
    if (fd < 0) {
        perror("connect");
        return 1;
    }
    tn_init(&tn, ttype, rows, cols, sock_send, &fd);
    tn_set_logon(&tn, logon);
    double end = now() + secs;
    uint8_t buf[8192];
    while (now() < end) {
        struct pollfd p = {fd, POLLIN, 0};
        if (poll(&p, 1, 100) > 0) {
            ssize_t k = recv(fd, buf, sizeof buf, 0);
            if (k <= 0)
                break;
            tn_input(&tn, buf, (size_t)k);
        }
    }
    close(fd);
    fprintf(stderr, "%d records, screen %dx%d\n", tn.records, tn.rows, tn.cols);

    fb_t fb = {calloc((size_t)w * h, 4), w, h, w};
    if (box) {
        const char *lines[RENDER_OVERLAY_LINES];
        int n = 0;
        for (char *l = strtok(box, "|"); l && n < RENDER_OVERLAY_LINES;
             l = strtok(NULL, "|"))
            lines[n++] = l;
        render_overlay(&rd, lines, n);
    }
    render_screen(&rd, &fb, &tn, 1);
    FILE *f = fopen(outp, "wb");
    if (!f) {
        perror(outp);
        return 1;
    }
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int i = 0; i < w * h; i++) {
        uint32_t v = fb.pix[i];
        fputc((int)(v >> 16) & 0xFF, f);
        fputc((int)(v >> 8) & 0xFF, f);
        fputc((int)v & 0xFF, f);
    }
    fclose(f);

    static tn_glyph_t g[TN_MAX_CELLS];
    tn_resolve(&tn, g);
    for (int r = 0; r < tn.rows; r++) {
        for (int k = 0; k < tn.cols; k++)
            put_utf8(stdout, g[r * tn.cols + k].cp);
        fputc('\n', stdout);
    }
    return 0;
}
