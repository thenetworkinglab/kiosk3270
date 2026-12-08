/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A TN3270 (RFC 1576) terminal as a state machine: bytes from the host
 * go in with tn_input(), bytes for the host come out through the send
 * callback, and the screen is a buffer of cells.  No sockets, no malloc,
 * no OS: the same code runs on Linux and on a microcontroller. */
#ifndef KIOSK_TN3270_H
#define KIOSK_TN3270_H

#include <stddef.h>
#include <stdint.h>

#ifndef TN_MAX_CELLS
#define TN_MAX_CELLS 16384      /* 14-bit addressing */
#endif
#ifndef TN_MAX_RECORD
#define TN_MAX_RECORD 32768
#endif

/* cell flags */
#define TN_FA 0x01              /* a field attribute; ch is the attribute */
#define TN_GE 0x02              /* ch is a Graphic Escape (APL) character */

/* colours (3270 colour codes X'F1'-X'F7' less X'F0'); 0 = default */
enum { TN_DEFAULT = 0, TN_BLUE, TN_RED, TN_PINK, TN_GREEN, TN_TURQUOISE,
       TN_YELLOW, TN_WHITE };
/* highlighting */
#define TN_HL_BLINK 0x01
#define TN_HL_REVERSE 0x02
#define TN_HL_UNDERSCORE 0x04

typedef struct {
    uint8_t ch, flags, fg, hl;
} tn_cell_t;

typedef void (*tn_send_fn)(void *ctx, const uint8_t *data, size_t len);

typedef struct {
    /* screen */
    int rows, cols;                 /* now: the default or the alternate */
    int alt_rows, alt_cols;
    tn_cell_t buf[TN_MAX_CELLS];
    int cursor;
    int kbd_locked;
    unsigned version;               /* changes with every update */
    /* Telnet */
    char ttype[32];
    int tstate;
    uint8_t verb;                   /* DO, DONT, WILL or WONT being read */
    uint8_t sb[64];
    int sblen;
    uint8_t rec[TN_MAX_RECORD];
    int reclen, rec_overflow;
    int in3270;                     /* BINARY and EOR both ways */
    int will_bin, do_bin, will_eor, do_eor;
    /* logging on by itself */
    char logon[96];
    int logon_done;
    int records;
    tn_send_fn send;
    void *ctx;
} tn_t;

/* ttype: "IBM-DYNAMIC" (rows x cols from the query reply) or a model
 * such as "IBM-3278-2-E".  rows, cols: the alternate (big) screen size. */
void tn_init(tn_t *t, const char *ttype, int rows, int cols,
             tn_send_fn send, void *ctx);
/* Text to type into the first input field and send with ENTER once the
 * host shows its first screen, e.g. "LOGON APPLID(NEWS)"; "" for none. */
void tn_set_logon(tn_t *t, const char *text);
void tn_input(tn_t *t, const uint8_t *data, size_t len);

/* What a cell shows: a Unicode character (0x20 for blanks, field
 * attributes and hidden fields) and resolved colours. */
typedef struct {
    uint32_t cp;
    uint8_t fg, hl;                 /* fg: TN_BLUE..TN_WHITE */
} tn_glyph_t;

/* Fill out[0 .. rows*cols-1]. */
void tn_resolve(const tn_t *t, tn_glyph_t *out);

#endif
