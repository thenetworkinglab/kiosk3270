/* SPDX-License-Identifier: GPL-3.0-or-later */
/* TN3270: Telnet negotiation (terminal type, binary, end of record), the
 * 3270 write commands and orders, and the Query Reply. */
#include <string.h>

#include "charset.h"
#include "tn3270.h"

/* Telnet */
#define IAC 255
#define DONT 254
#define DO 253
#define WONT 252
#define WILL 251
#define SB 250
#define SE 240
#define EOR 239
#define OPT_BINARY 0
#define OPT_TTYPE 24
#define OPT_EOR 25
#define TTYPE_IS 0
#define TTYPE_SEND 1

enum { T_DATA, T_IAC, T_OPT, T_SB, T_SB_IAC };

/* 3270 orders */
#define O_PT 0x05
#define O_GE 0x08
#define O_SBA 0x11
#define O_EUA 0x12
#define O_IC 0x13
#define O_SF 0x1D
#define O_SA 0x28
#define O_SFE 0x29
#define O_MF 0x2C
#define O_RA 0x3C

#define FA_PROTECTED 0x20
#define FA_DISPLAY 0x0C         /* 08 = intensified, 0C = hidden */

#define AID_NONE 0x60
#define AID_ENTER 0x7D
#define AID_SF 0x88

/* 6-bit value -> graphic byte, for 12-bit addresses */
static const uint8_t codes[64] = {
    0x40, 0xC1, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7,
    0xC8, 0xC9, 0x4A, 0x4B, 0x4C, 0x4D, 0x4E, 0x4F,
    0x50, 0xD1, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7,
    0xD8, 0xD9, 0x5A, 0x5B, 0x5C, 0x5D, 0x5E, 0x5F,
    0x60, 0x61, 0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7,
    0xE8, 0xE9, 0x6A, 0x6B, 0x6C, 0x6D, 0x6E, 0x6F,
    0xF0, 0xF1, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7,
    0xF8, 0xF9, 0x7A, 0x7B, 0x7C, 0x7D, 0x7E, 0x7F,
};

static int size(const tn_t *t) { return t->rows * t->cols; }

static void out(tn_t *t, const uint8_t *d, size_t n)
{
    if (t->send)
        t->send(t->ctx, d, n);
}

static void opt(tn_t *t, uint8_t verb, uint8_t o)
{
    uint8_t b[3] = {IAC, verb, o};
    out(t, b, 3);
}

/* a 3270 record to the host: IAC doubled, then IAC EOR */
static void send_record(tn_t *t, const uint8_t *d, size_t n)
{
    uint8_t buf[256];
    size_t k = 0;
    for (size_t i = 0; i < n; i++) {
        if (k + 2 > sizeof buf) {
            out(t, buf, k);
            k = 0;
        }
        buf[k++] = d[i];
        if (d[i] == IAC)
            buf[k++] = IAC;
    }
    buf[k++] = IAC;
    if (k + 1 > sizeof buf) {
        out(t, buf, k);
        k = 0;
    }
    buf[k++] = EOR;
    out(t, buf, k);
}

static int addr_in(const tn_t *t, uint8_t b1, uint8_t b2)
{
    int a = (b1 & 0xC0) == 0 ? ((b1 & 0x3F) << 8) | b2
                             : ((b1 & 0x3F) << 6) | (b2 & 0x3F);
    int n = size(t);
    return n ? a % n : 0;
}

static void addr_out(int a, uint8_t *b)
{
    if (a < 4096) {
        b[0] = codes[(a >> 6) & 0x3F];
        b[1] = codes[a & 0x3F];
    } else {
        b[0] = (uint8_t)((a >> 8) & 0x3F);
        b[1] = (uint8_t)(a & 0xFF);
    }
}

void tn_init(tn_t *t, const char *ttype, int rows, int cols,
             tn_send_fn send, void *ctx)
{
    memset(t, 0, sizeof *t);
    strncpy(t->ttype, ttype, sizeof t->ttype - 1);
    if (rows < 24) rows = 24;
    if (cols < 80) cols = 80;
    while (rows * cols >= TN_MAX_CELLS)
        rows--;
    t->alt_rows = rows;
    t->alt_cols = cols;
    t->rows = 24;
    t->cols = 80;
    t->kbd_locked = 1;
    t->send = send;
    t->ctx = ctx;
}

void tn_set_logon(tn_t *t, const char *text)
{
    strncpy(t->logon, text ? text : "", sizeof t->logon - 1);
    t->logon_done = 0;
}

static void erase(tn_t *t, int alt)
{
    t->rows = alt ? t->alt_rows : 24;
    t->cols = alt ? t->alt_cols : 80;
    memset(t->buf, 0, sizeof(tn_cell_t) * (size_t)size(t));
    t->cursor = 0;
}

/* the field attribute governing address a, or -1 (unformatted) */
static int field_of(const tn_t *t, int a)
{
    int n = size(t);
    for (int i = 0; i < n; i++) {
        int p = (a - i + n) % n;
        if (t->buf[p].flags & TN_FA)
            return p;
    }
    return -1;
}

static int first_input(const tn_t *t)
{
    int n = size(t);
    for (int p = 0; p < n; p++)
        if ((t->buf[p].flags & TN_FA) && !(t->buf[p].ch & FA_PROTECTED))
            return (p + 1) % n;
    return -1;
}

/* -- the Query Reply ------------------------------------------------------- */
static size_t qr(uint8_t *b, uint8_t qcode, const uint8_t *body, size_t n)
{
    size_t len = n + 4;
    b[0] = (uint8_t)(len >> 8);
    b[1] = (uint8_t)len;
    b[2] = 0x81;
    b[3] = qcode;
    memcpy(b + 4, body, n);
    return len;
}

static void query_reply(tn_t *t)
{
    uint8_t r[512];
    size_t k = 0;
    int w = t->alt_cols, h = t->alt_rows, cells = w * h;
    r[k++] = AID_SF;
    static const uint8_t summary[] = {0x80, 0x81, 0x85, 0x86, 0x87, 0x88,
                                      0xA6};
    k += qr(r + k, 0x80, summary, sizeof summary);
    const uint8_t usable[] = {
        0x01, 0x00, (uint8_t)(w >> 8), (uint8_t)w, (uint8_t)(h >> 8),
        (uint8_t)h, 0x00, 0x00, 0x0A, 0x02, 0xE5, 0x00, 0x02, 0x00, 0x6F,
        0x09, 0x0C, (uint8_t)(cells >> 8), (uint8_t)cells};
    k += qr(r + k, 0x81, usable, sizeof usable);
    /* character sets: graphic escape; the base set (CP 037) and the APL
     * set (CP 310) */
    static const uint8_t charsets[] = {
        0x82, 0x00, 0x09, 0x0C, 0x00, 0x00, 0x00, 0x00, 0x07,
        0x00, 0x10, 0x00, 0x02, 0xB9, 0x00, 0x25,
        0x01, 0x00, 0xF1, 0x03, 0xC3, 0x01, 0x36};
    k += qr(r + k, 0x85, charsets, sizeof charsets);
    static const uint8_t color[] = {
        0x00, 0x08, 0x00, 0xF4, 0xF1, 0xF1, 0xF2, 0xF2, 0xF3, 0xF3,
        0xF4, 0xF4, 0xF5, 0xF5, 0xF6, 0xF6, 0xF7, 0xF7};
    k += qr(r + k, 0x86, color, sizeof color);
    static const uint8_t hilite[] = {0x04, 0x00, 0xF0, 0xF1, 0xF1, 0xF2,
                                     0xF2, 0xF4, 0xF4};
    k += qr(r + k, 0x87, hilite, sizeof hilite);
    static const uint8_t modes[] = {0x00, 0x01, 0x02};
    k += qr(r + k, 0x88, modes, sizeof modes);
    const uint8_t implicit[] = {
        0x00, 0x00, 0x0B, 0x01, 0x00, 0x00, 80, 0x00, 24,
        (uint8_t)(w >> 8), (uint8_t)w, (uint8_t)(h >> 8), (uint8_t)h};
    k += qr(r + k, 0xA6, implicit, sizeof implicit);
    send_record(t, r, k);
}

/* -- inbound (to the host) --------------------------------------------------- */
static void send_read_modified(tn_t *t, uint8_t aid)
{
    uint8_t r[8];
    r[0] = aid;
    addr_out(t->cursor, r + 1);
    send_record(t, r, 3);
}

static void type_logon(tn_t *t)
{
    int p = first_input(t);
    if (p < 0 || !t->logon[0])
        return;
    uint8_t r[128];
    size_t k = 0, n = strlen(t->logon);
    int end = (p + (int)n) % size(t);
    r[k++] = AID_ENTER;
    addr_out(end, r + k);
    k += 2;
    r[k++] = O_SBA;
    addr_out(p, r + k);
    k += 2;
    for (size_t i = 0; i < n && k < sizeof r; i++) {
        uint8_t c = (uint8_t)t->logon[i];
        r[k++] = c < 0x80 ? ascii_to_ebcdic[c] : 0x40;
    }
    send_record(t, r, k);
    t->logon_done = 1;
    t->kbd_locked = 1;
}

/* -- outbound (from the host) ------------------------------------------------ */
static void put(tn_t *t, int *ba, uint8_t ch, uint8_t flags, uint8_t fg,
                uint8_t hl)
{
    tn_cell_t *c = &t->buf[*ba];
    c->ch = ch;
    c->flags = flags;
    c->fg = fg;
    c->hl = hl;
    *ba = (*ba + 1) % size(t);
}

static void ext_attr(tn_cell_t *c, uint8_t type, uint8_t v)
{
    if (type == 0xC0) {                 /* the basic field attribute */
        c->ch = v;
    } else if (type == 0x42) {          /* colour */
        c->fg = (v >= 0xF1 && v <= 0xF7) ? (uint8_t)(v - 0xF0) : 0;
    } else if (type == 0x41) {          /* highlighting */
        c->hl = v == 0xF1 ? TN_HL_BLINK : v == 0xF2 ? TN_HL_REVERSE
              : v == 0xF4 ? TN_HL_UNDERSCORE : 0;
    }
}

static void do_write(tn_t *t, const uint8_t *d, int n)
{
    int ba = t->cursor;
    uint8_t sa_fg = 0, sa_hl = 0;
    int i = 0;
    if (n < 1)
        return;
    uint8_t wcc = d[i++];
    int restore = wcc & 0x02;
    while (i < n) {
        uint8_t o = d[i++];
        switch (o) {
        case O_SBA:
            if (i + 1 < n)
                ba = addr_in(t, d[i], d[i + 1]);
            i += 2;
            break;
        case O_SF:
            if (i < n)
                put(t, &ba, d[i], TN_FA, 0, 0);
            i++;
            break;
        case O_SFE: {
            int np = i < n ? d[i++] : 0;
            tn_cell_t c = {0, TN_FA, 0, 0};
            for (int k = 0; k < np && i + 1 < n; k++, i += 2)
                ext_attr(&c, d[i], d[i + 1]);
            put(t, &ba, c.ch, TN_FA, c.fg, c.hl);
            break;
        }
        case O_MF: {
            int np = i < n ? d[i++] : 0;
            tn_cell_t *c = &t->buf[ba];
            for (int k = 0; k < np && i + 1 < n; k++, i += 2)
                if (c->flags & TN_FA)
                    ext_attr(c, d[i], d[i + 1]);
            ba = (ba + 1) % size(t);
            break;
        }
        case O_SA:
            if (i + 1 < n) {
                tn_cell_t c = {0, 0, sa_fg, sa_hl};
                if (d[i] == 0x00)
                    c.fg = c.hl = 0;
                else
                    ext_attr(&c, d[i], d[i + 1]);
                sa_fg = c.fg;
                sa_hl = c.hl;
            }
            i += 2;
            break;
        case O_IC:
            t->cursor = ba;
            break;
        case O_PT: {
            int sz = size(t);
            for (int k = 0; k < sz; k++) {
                int p = (ba + k) % sz;
                if ((t->buf[p].flags & TN_FA)
                        && !(t->buf[p].ch & FA_PROTECTED)) {
                    ba = (p + 1) % sz;
                    break;
                }
            }
            break;
        }
        case O_RA: {
            if (i + 2 >= n) {
                i = n;
                break;
            }
            int stop = addr_in(t, d[i], d[i + 1]);
            i += 2;
            uint8_t ch = d[i++], fl = 0;
            if (ch == O_GE && i < n) {
                ch = d[i++];
                fl = TN_GE;
            }
            do {                /* to stop; the whole buffer if ba == stop */
                put(t, &ba, ch, fl, sa_fg, sa_hl);
            } while (ba != stop);
            break;
        }
        case O_EUA: {
            if (i + 1 >= n) {
                i = n;
                break;
            }
            int stop = addr_in(t, d[i], d[i + 1]);
            i += 2;
            do {
                int f = field_of(t, ba);
                tn_cell_t *c = &t->buf[ba];
                if (!(c->flags & TN_FA)
                        && (f < 0 || !(t->buf[f].ch & FA_PROTECTED)))
                    c->ch = 0;
                ba = (ba + 1) % size(t);
            } while (ba != stop);
            break;
        }
        case O_GE:
            if (i < n)
                put(t, &ba, d[i++], TN_GE, sa_fg, sa_hl);
            break;
        default:
            put(t, &ba, o, 0, sa_fg, sa_hl);
            break;
        }
    }
    if (restore)
        t->kbd_locked = 0;
}

static void do_wsf(tn_t *t, const uint8_t *d, int n)
{
    int i = 0;
    while (i + 3 <= n) {
        int len = (d[i] << 8) | d[i + 1];
        if (len == 0)
            len = n - i;
        if (len < 3 || i + len > n)
            break;
        const uint8_t *sf = d + i;
        if (sf[2] == 0x01 && len >= 5 && (sf[4] == 0x02 || sf[4] == 0x03))
            query_reply(t);                     /* Read Partition Query */
        else if (sf[2] == 0x03 && len >= 4)     /* Erase/Reset */
            erase(t, sf[3] & 0x80);
        i += len;
    }
}

static void record(tn_t *t, const uint8_t *d, int n)
{
    if (n < 1)
        return;
    t->records++;
    switch (d[0]) {
    case 0xF1: case 0x01:                       /* Write */
        do_write(t, d + 1, n - 1);
        break;
    case 0xF5: case 0x05:                       /* Erase/Write */
        erase(t, 0);
        do_write(t, d + 1, n - 1);
        break;
    case 0x7E: case 0x0D:                       /* Erase/Write Alternate */
        erase(t, 1);
        do_write(t, d + 1, n - 1);
        break;
    case 0x6F: case 0x0F: {                     /* Erase All Unprotected */
        int sz = size(t);
        for (int p = 0; p < sz; p++) {
            int f = field_of(t, p);
            if (!(t->buf[p].flags & TN_FA)
                    && (f < 0 || !(t->buf[f].ch & FA_PROTECTED)))
                t->buf[p].ch = 0;
        }
        t->kbd_locked = 0;
        break;
    }
    case 0xF3: case 0x11:                       /* Write Structured Field */
        do_wsf(t, d + 1, n - 1);
        break;
    case 0xF2: case 0x02:                       /* Read Buffer */
    case 0xF6: case 0x06:                       /* Read Modified */
    case 0x6E: case 0x0E:                       /* Read Modified All */
        send_read_modified(t, AID_NONE);
        break;
    default:
        break;
    }
    t->version++;
    if (!t->logon_done && t->logon[0] && !t->kbd_locked
            && first_input(t) >= 0)
        type_logon(t);
}

/* -- Telnet --------------------------------------------------------------------- */
static void negotiate(tn_t *t, uint8_t verb, uint8_t o)
{
    int ok = o == OPT_BINARY || o == OPT_EOR || o == OPT_TTYPE;
    if (verb == DO) {
        opt(t, ok ? WILL : WONT, o);
        if (o == OPT_BINARY) t->will_bin = ok;
        if (o == OPT_EOR) t->will_eor = ok;
    } else if (verb == WILL) {
        int agree = o == OPT_BINARY || o == OPT_EOR;
        opt(t, agree ? DO : DONT, o);
        if (o == OPT_BINARY) t->do_bin = agree;
        if (o == OPT_EOR) t->do_eor = agree;
    } else if (verb == DONT) {
        opt(t, WONT, o);
    }                                           /* WONT: nothing to say */
    t->in3270 = t->will_bin && t->do_bin && t->will_eor && t->do_eor;
}

static void subneg(tn_t *t)
{
    if (t->sblen >= 2 && t->sb[0] == OPT_TTYPE && t->sb[1] == TTYPE_SEND) {
        uint8_t b[48];
        size_t n = strlen(t->ttype), k = 0;
        b[k++] = IAC; b[k++] = SB; b[k++] = OPT_TTYPE; b[k++] = TTYPE_IS;
        memcpy(b + k, t->ttype, n);
        k += n;
        b[k++] = IAC; b[k++] = SE;
        out(t, b, k);
    }
}

void tn_input(tn_t *t, const uint8_t *d, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        uint8_t c = d[i];
        switch (t->tstate) {
        case T_DATA:
            if (c == IAC)
                t->tstate = T_IAC;
            else if (t->reclen < TN_MAX_RECORD)
                t->rec[t->reclen++] = c;
            else
                t->rec_overflow = 1;
            break;
        case T_IAC:
            t->tstate = T_DATA;
            if (c == IAC) {
                if (t->reclen < TN_MAX_RECORD)
                    t->rec[t->reclen++] = c;
            } else if (c == EOR) {
                if (!t->rec_overflow)
                    record(t, t->rec, t->reclen);
                t->reclen = 0;
                t->rec_overflow = 0;
            } else if (c == DO || c == DONT || c == WILL || c == WONT) {
                t->verb = c;
                t->tstate = T_OPT;
            } else if (c == SB) {
                t->sblen = 0;
                t->tstate = T_SB;
            }
            break;
        case T_OPT:
            negotiate(t, t->verb, c);
            t->tstate = T_DATA;
            break;
        case T_SB:
            if (c == IAC)
                t->tstate = T_SB_IAC;
            else if (t->sblen < (int)sizeof t->sb)
                t->sb[t->sblen++] = c;
            break;
        case T_SB_IAC:
            if (c == SE) {
                subneg(t);
                t->tstate = T_DATA;
            } else {
                if (t->sblen < (int)sizeof t->sb)
                    t->sb[t->sblen++] = c;
                t->tstate = T_SB;
            }
            break;
        }
    }
}

/* -- what the screen shows -------------------------------------------------------- */
static uint8_t base_colour(uint8_t fa)
{
    int prot = fa & FA_PROTECTED;
    int bright = (fa & FA_DISPLAY) == 0x08;
    return prot ? (bright ? TN_WHITE : TN_BLUE)
                : (bright ? TN_RED : TN_GREEN);
}

void tn_resolve(const tn_t *t, tn_glyph_t *o)
{
    int n = size(t);
    int f = field_of(t, n - 1);         /* the field at address 0 */
    uint8_t ffg = TN_GREEN, fhl = 0, hidden = 0;
    if (f >= 0) {
        const tn_cell_t *c = &t->buf[f];
        ffg = c->fg ? c->fg : base_colour(c->ch);
        fhl = c->hl;
        hidden = (c->ch & FA_DISPLAY) == FA_DISPLAY;
    }
    for (int p = 0; p < n; p++) {
        const tn_cell_t *c = &t->buf[p];
        if (c->flags & TN_FA) {
            ffg = c->fg ? c->fg : base_colour(c->ch);
            fhl = c->hl;
            hidden = (c->ch & FA_DISPLAY) == FA_DISPLAY;
            o[p] = (tn_glyph_t){0x20, ffg, 0};
            continue;
        }
        uint32_t cp = 0x20;
        if (!hidden && c->ch) {
            if (c->flags & TN_GE)
                cp = ge310[c->ch] ? ge310[c->ch] : '?';
            else
                cp = ebcdic037[c->ch];
        }
        o[p] = (tn_glyph_t){cp, c->fg ? c->fg : ffg, c->hl ? c->hl : fhl};
    }
}
