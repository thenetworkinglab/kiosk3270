/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "conf.h"

void conf_defaults(kconf_t *c)
{
    memset(c, 0, sizeof *c);
    strcpy(c->port, "23");
    strcpy(c->terminal, "IBM-DYNAMIC");
    c->retry = 10;
    c->setup_port = 80;
}

static int is_space(char ch) { return ch == ' ' || ch == '\t' || ch == '\r'; }

/* the key a line sets, as "key" at p..; returns its length (0 = none) */
static int key_at(const char *p, const char *end, const char **value)
{
    const char *k = p;
    while (p < end && (*p == '_' || (*p >= 'a' && *p <= 'z')
                       || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9')))
        p++;
    int n = (int)(p - k);
    while (p < end && is_space(*p))
        p++;
    if (!n || p >= end || *p != '=')
        return 0;
    p++;
    while (p < end && is_space(*p))
        p++;
    *value = p;
    return n;
}

static void copy_value(char *dst, int size, const char *v, const char *end)
{
    while (end > v && is_space(end[-1]))
        end--;
    int n = (int)(end - v);
    if (n >= size)
        n = size - 1;
    memcpy(dst, v, (size_t)n);
    dst[n] = 0;
}

void conf_parse(kconf_t *c, const char *text)
{
    conf_defaults(c);
    const char *p = text;
    while (*p) {
        const char *end = strchr(p, '\n');
        if (!end)
            end = p + strlen(p);
        const char *s = p, *v;
        while (s < end && is_space(*s))
            s++;
        int n = s < end && *s != '#' ? key_at(s, end, &v) : 0;
        char val[128];
        if (n) {
            copy_value(val, sizeof val, v, end);
#define KEY(name) (n == (int)strlen(name) && !strncmp(s, name, (size_t)n))
            if (KEY("host"))
                snprintf(c->host, sizeof c->host, "%s", val);
            else if (KEY("port"))
                snprintf(c->port, sizeof c->port, "%s", val);
            else if (KEY("terminal"))
                snprintf(c->terminal, sizeof c->terminal, "%s", val);
            else if (KEY("logon"))
                snprintf(c->logon, sizeof c->logon, "%s", val);
            else if (KEY("columns"))
                c->columns = atoi(val);
            else if (KEY("rows"))
                c->rows = atoi(val);
            else if (KEY("retry"))
                c->retry = atoi(val) > 0 ? atoi(val) : 10;
            else if (KEY("mode"))
                snprintf(c->mode, sizeof c->mode, "%s", val);
            else if (KEY("setup_port"))
                c->setup_port = atoi(val);
#undef KEY
        }
        p = *end ? end + 1 : end;
    }
}

/* -- writing ------------------------------------------------------------------- */
static const char *const KEYS[] = {"host", "port", "logon", "terminal",
                                   "columns", "mode"};
#define NKEYS 6

/* the value for KEYS[k]; returns 0 when it is unset (comment it out) */
static int value_for(const kconf_t *c, int k, char *buf, int size)
{
    switch (k) {
    case 0: snprintf(buf, (size_t)size, "%s", c->host); return 1;
    case 1: snprintf(buf, (size_t)size, "%s", c->port); return 1;
    case 2: snprintf(buf, (size_t)size, "%s", c->logon); return 1;
    case 3: snprintf(buf, (size_t)size, "%s", c->terminal); return 1;
    case 4: snprintf(buf, (size_t)size, "%d", c->columns);
        return c->columns > 0;
    default: snprintf(buf, (size_t)size, "%s", c->mode); return c->mode[0];
    }
}

/* which key a line is about: KEYS index, or -1; *commented if "#key =" */
static int line_key(const char *p, const char *end, int *commented)
{
    const char *v;
    while (p < end && is_space(*p))
        p++;
    *commented = 0;
    if (p < end && *p == '#') {
        *commented = 1;
        p++;
        while (p < end && is_space(*p))
            p++;
    }
    int n = key_at(p, end, &v);
    for (int k = 0; n && k < NKEYS; k++)
        if (n == (int)strlen(KEYS[k]) && !strncmp(p, KEYS[k], (size_t)n))
            return k;
    return -1;
}

typedef struct {
    char *out;
    int size, n, overflow;
} outbuf_t;

static void put(outbuf_t *o, const char *s, int len)
{
    if (o->n + len + 1 > o->size) {
        o->overflow = 1;
        return;
    }
    memcpy(o->out + o->n, s, (size_t)len);
    o->n += len;
    o->out[o->n] = 0;
}

static void put_setting(outbuf_t *o, int k, const char *val)
{
    char line[200];
    int len = val[0] ? snprintf(line, sizeof line, "%s = %s\n", KEYS[k], val)
                     : snprintf(line, sizeof line, "%s =\n", KEYS[k]);
    put(o, line, len < (int)sizeof line ? len : (int)sizeof line - 1);
}

int conf_write(const kconf_t *c, const char *old, char *out, int size)
{
    outbuf_t o = {out, size, 0, 0};
    int active[NKEYS], comment[NKEYS], done[NKEYS] = {0};
    char val[NKEYS][128];
    int set[NKEYS];
    for (int k = 0; k < NKEYS; k++) {
        active[k] = comment[k] = 0;
        set[k] = value_for(c, k, val[k], sizeof val[k]);
    }
    if (size > 0)
        out[0] = 0;
    /* first pass: which keys have a line, and which only a comment */
    for (const char *p = old; *p;) {
        const char *end = strchr(p, '\n');
        if (!end)
            end = p + strlen(p);
        int cm, k = line_key(p, end, &cm);
        if (k >= 0)
            (cm ? comment : active)[k] = 1;
        p = *end ? end + 1 : end;
    }
    for (const char *p = old; *p;) {
        const char *end = strchr(p, '\n');
        if (!end)
            end = p + strlen(p);
        int cm, k = line_key(p, end, &cm);
        int len = (int)(end - p);
        if (k >= 0 && !cm) {
            if (!done[k] && set[k]) {
                put_setting(&o, k, val[k]);
            } else {                        /* unset, or a second line */
                put(&o, "#", 1);
                put(&o, p, len);
                put(&o, "\n", 1);
            }
            done[k] = 1;
        } else if (k >= 0 && !active[k] && !done[k] && set[k]) {
            put_setting(&o, k, val[k]);     /* the comment becomes the line */
            done[k] = 1;
        } else {
            put(&o, p, len);
            put(&o, "\n", 1);
        }
        p = *end ? end + 1 : end;
    }
    for (int k = 0; k < NKEYS; k++)
        if (!done[k] && set[k])
            put_setting(&o, k, val[k]);
    return o.overflow ? -1 : o.n;
}
