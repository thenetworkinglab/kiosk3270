/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The setup page: a small HTTP server as a state machine.  The front end
 * owns the sockets: it calls setup_accept() for a new connection, feeds
 * the bytes it reads to setup_input(), and sends what comes out through
 * ops.send, closing when ops.close says so.  What the settings mean (the
 * screen, Wi-Fi, saving) is up to the front end, through ops.
 *
 * Saving needs the code the monitor shows (ops.show_code) when the page
 * asks for it, so only someone who can see the screen can change it.  On
 * the kiosk's own hotspot (setup_t.open) the Wi-Fi password already
 * proves that, and no code is asked for. */
#ifndef KIOSK_SETUP_H
#define KIOSK_SETUP_H

#include <stddef.h>
#include <stdint.h>

#include "conf.h"

#define SETUP_CONNS 4
#define SETUP_IN 4096                   /* a request, headers and body */
#define SETUP_OUT 8192                  /* a JSON reply */
#define SETUP_TRIES 5                   /* wrong codes before a new one */
#define SETUP_CODE_MS (5 * 60 * 1000)
#define SETUP_TOKEN_MS (30 * 60 * 1000)

typedef struct {
    void *ctx;
    void (*send)(void *ctx, int slot, const void *data, size_t len);
    void (*close)(void *ctx, int slot);
    /* The device's state as JSON members, without the braces, e.g.
     * "screen":{...},"wifi":{...}.  Returns the length (< size). */
    int (*state)(void *ctx, char *out, int size);
    /* Each returns NULL when done, or a message saying why not. */
    const char *(*save)(void *ctx, const kconf_t *c);
    const char *(*try_mode)(void *ctx, const char *mode);
    const char *(*keep_mode)(void *ctx);
    const char *(*wifi)(void *ctx, const char *ssid, const char *psk);
    void (*scan)(void *ctx);
    void (*show_code)(void *ctx, const char *code);  /* "" = hide it */
    uint32_t (*random)(void *ctx);
    uint32_t (*now)(void *ctx);                      /* milliseconds */
} setup_ops_t;

typedef struct {
    int used;
    int len;
    char in[SETUP_IN + 1];
} setup_conn_t;

typedef struct {
    setup_ops_t ops;
    const kconf_t *conf;                /* the settings in use */
    int open;                           /* no code needed */
    char code[8];                       /* "" = none showing */
    uint32_t code_until;
    int tries;
    char token[33];
    uint32_t token_until;
    setup_conn_t conn[SETUP_CONNS];
    char out[SETUP_OUT];
} setup_t;

void setup_init(setup_t *s, const setup_ops_t *ops, const kconf_t *conf);
/* A new connection: its slot, or -1 when all are busy (close it). */
int setup_accept(setup_t *s);
void setup_input(setup_t *s, int slot, const uint8_t *data, size_t len);
/* The other end went away. */
void setup_closed(setup_t *s, int slot);
/* Call now and then: takes the code off the screen when it runs out. */
void setup_poll(setup_t *s);

/* For ops.state: s as a JSON string with its quotes.  Returns the
 * length written (out is always terminated). */
int setup_json_str(char *out, int size, const char *s);

extern const char setup_page[];
extern const unsigned setup_page_len;

#endif
