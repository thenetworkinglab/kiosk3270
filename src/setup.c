/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "setup.h"

void setup_init(setup_t *s, const setup_ops_t *ops, const kconf_t *conf)
{
    memset(s, 0, sizeof *s);
    s->ops = *ops;
    s->conf = conf;
}

static int later(uint32_t t, uint32_t now) { return (int32_t)(t - now) > 0; }

int setup_accept(setup_t *s)
{
    for (int i = 0; i < SETUP_CONNS; i++)
        if (!s->conn[i].used) {
            s->conn[i].used = 1;
            s->conn[i].len = 0;
            return i;
        }
    return -1;
}

void setup_closed(setup_t *s, int slot)
{
    if (slot >= 0 && slot < SETUP_CONNS)
        s->conn[slot].used = 0;
}

static void hide_code(setup_t *s)
{
    if (s->code[0]) {
        s->code[0] = 0;
        s->ops.show_code(s->ops.ctx, "");
    }
}

void setup_poll(setup_t *s)
{
    if (s->code[0] && !later(s->code_until, s->ops.now(s->ops.ctx)))
        hide_code(s);
}

/* -- JSON and forms --------------------------------------------------------------- */
int setup_json_str(char *out, int size, const char *str)
{
    int n = 0;
    if (size < 3) {
        if (size > 0)
            out[0] = 0;
        return 0;
    }
    out[n++] = '"';
    for (const unsigned char *p = (const unsigned char *)str; *p; p++) {
        char esc[8];
        int k;
        if (*p == '"' || *p == '\\')
            k = snprintf(esc, sizeof esc, "\\%c", *p);
        else if (*p < 0x20)
            k = snprintf(esc, sizeof esc, "\\u%04x", *p);
        else {
            esc[0] = (char)*p;
            k = 1;
        }
        if (n + k + 2 > size)
            break;
        memcpy(out + n, esc, (size_t)k);
        n += k;
    }
    out[n++] = '"';
    out[n] = 0;
    return n;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* key's value in an application/x-www-form-urlencoded string: 1 found,
 * 0 not there, -1 too long.  %00 comes out as 0x01, which no check
 * accepts. */
static int form_get(const char *form, const char *key, char *out, int size)
{
    size_t kl = strlen(key);
    for (const char *p = form; p && *p;) {
        const char *amp = strchr(p, '&');
        const char *end = amp ? amp : p + strlen(p);
        if ((size_t)(end - p) > kl && !strncmp(p, key, kl) && p[kl] == '=') {
            int n = 0;
            for (const char *q = p + kl + 1; q < end; q++) {
                int c = (unsigned char)*q;
                if (c == '+')
                    c = ' ';
                else if (c == '%' && end - q >= 3 && hexval(q[1]) >= 0
                         && hexval(q[2]) >= 0) {
                    c = hexval(q[1]) * 16 + hexval(q[2]);
                    q += 2;
                    if (!c)
                        c = 1;
                }
                if (n + 1 >= size)
                    return -1;
                out[n++] = (char)c;
            }
            out[n] = 0;
            return 1;
        }
        p = amp ? amp + 1 : NULL;
    }
    if (size > 0)
        out[0] = 0;
    return 0;
}

/* printable ASCII only (no control characters, nothing 8-bit) */
static int printable(const char *v)
{
    for (; *v; v++)
        if ((unsigned char)*v < 0x20 || (unsigned char)*v > 0x7E)
            return 0;
    return 1;
}

static int all_of(const char *v, const char *allowed)
{
    for (; *v; v++) {
        char c = *v;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
              || (c >= '0' && c <= '9') || strchr(allowed, c)))
            return 0;
    }
    return 1;
}

static int digits(const char *v)
{
    if (!*v)
        return 0;
    for (; *v; v++)
        if (*v < '0' || *v > '9')
            return 0;
    return 1;
}

/* -- replies ------------------------------------------------------------------------- */
static int reply(setup_t *s, int slot, const char *status, const char *type,
                  const void *body, size_t len)
{
    char head[256];
    int n = snprintf(head, sizeof head,
                     "HTTP/1.1 %s\r\nContent-Type: %s\r\n"
                     "Content-Length: %u\r\nCache-Control: no-store\r\n"
                     "Connection: close\r\n\r\n", status, type, (unsigned)len);
    s->ops.send(s->ops.ctx, slot, head, (size_t)n);
    if (len)
        s->ops.send(s->ops.ctx, slot, body, len);
    s->ops.close(s->ops.ctx, slot);
    s->conn[slot].used = 0;
    return 0;
}

static int reply_json(setup_t *s, int slot, const char *status,
                       const char *json)
{
    reply(s, slot, status, "application/json", json, strlen(json));
    return 0;
}

static int reply_result(setup_t *s, int slot, const char *err)
{
    if (!err) {
        reply_json(s, slot, "200 OK", "{\"ok\":true}");
        return 0;
    }
    int n = snprintf(s->out, sizeof s->out, "{\"ok\":false,\"error\":");
    n += setup_json_str(s->out + n, (int)sizeof s->out - n - 1, err);
    strcpy(s->out + n, "}");
    reply_json(s, slot, "200 OK", s->out);
    return 0;
}

/* -- the lock ---------------------------------------------------------------------------- */
static void new_code(setup_t *s)
{
    snprintf(s->code, sizeof s->code, "%04u",
             (unsigned)(s->ops.random(s->ops.ctx) % 10000));
    s->tries = 0;
    s->code_until = s->ops.now(s->ops.ctx) + SETUP_CODE_MS;
    s->ops.show_code(s->ops.ctx, s->code);
}

static int unlocked(setup_t *s, const char *form)
{
    if (s->open)
        return 1;
    char t[40];
    uint32_t now = s->ops.now(s->ops.ctx);
    if (!s->token[0] || !later(s->token_until, now)
            || form_get(form, "t", t, sizeof t) != 1)
        return 0;
    unsigned diff = strlen(t) != 32;
    for (int i = 0; i < 32 && t[i]; i++)
        diff |= (unsigned)(t[i] ^ s->token[i]);
    if (diff)
        return 0;
    s->token_until = now + SETUP_TOKEN_MS;
    return 1;
}

static int unlock(setup_t *s, int slot, const char *form)
{
    char code[16];
    if (s->open) {
        reply_json(s, slot, "200 OK", "{\"ok\":true,\"token\":\"\"}");
        return 0;
    }
    if (!s->code[0]) {
        reply_result(s, slot, "That code has run out. Ask for a new one.");
        return 0;
    }
    if (form_get(form, "code", code, sizeof code) != 1
            || strcmp(code, s->code)) {
        if (++s->tries >= SETUP_TRIES) {
            new_code(s);
            reply_result(s, slot, "Wrong code. The monitor shows a new one.");
        } else {
            reply_result(s, slot, "Wrong code.");
        }
        return 0;
    }
    for (int i = 0; i < 32; i += 8)
        snprintf(s->token + i, 9, "%08x", (unsigned)s->ops.random(s->ops.ctx));
    s->token_until = s->ops.now(s->ops.ctx) + SETUP_TOKEN_MS;
    hide_code(s);
    snprintf(s->out, sizeof s->out, "{\"ok\":true,\"token\":\"%s\"}",
             s->token);
    reply_json(s, slot, "200 OK", s->out);
    return 0;
}

/* -- the requests --------------------------------------------------------------------- */
static int state(setup_t *s, int slot, const char *query)
{
    int ok = unlocked(s, query);
    int n = snprintf(s->out, sizeof s->out,
                     "{\"open\":%s,\"unlocked\":%s,\"code\":%s",
                     s->open ? "true" : "false", ok ? "true" : "false",
                     s->code[0] ? "true" : "false");
    if (ok) {
        const kconf_t *c = s->conf;
        int room = (int)sizeof s->out - 2;
        n += snprintf(s->out + n, (size_t)(room - n), ",\"conf\":{\"host\":");
        n += setup_json_str(s->out + n, room - n, c->host);
        n += snprintf(s->out + n, (size_t)(room - n), ",\"port\":");
        n += setup_json_str(s->out + n, room - n, c->port);
        n += snprintf(s->out + n, (size_t)(room - n), ",\"logon\":");
        n += setup_json_str(s->out + n, room - n, c->logon);
        n += snprintf(s->out + n, (size_t)(room - n), ",\"terminal\":");
        n += setup_json_str(s->out + n, room - n, c->terminal);
        n += snprintf(s->out + n, (size_t)(room - n), ",\"columns\":%d,"
                      "\"mode\":", c->columns);
        n += setup_json_str(s->out + n, room - n, c->mode);
        n += snprintf(s->out + n, (size_t)(room - n), "}");
        if (n < room - 1) {
            s->out[n++] = ',';
            int k = s->ops.state(s->ops.ctx, s->out + n, room - n);
            if (k > 0 && k < room - n)
                n += k;
            else
                n--;                        /* no state after all */
        }
    }
    s->out[n++] = '}';
    s->out[n] = 0;
    reply_json(s, slot, "200 OK", s->out);
    return 0;
}

static int save(setup_t *s, int slot, const char *form)
{
    kconf_t c = *s->conf;
    char v[160];
    int r;
    if ((r = form_get(form, "host", v, sizeof c.host)) != 0) {
        if (r < 0 || !v[0] || !all_of(v, ".-_:"))
            return reply_result(s, slot, "The host should be a name or an "
                                "address, such as news.example.com.");
        strcpy(c.host, v);
    }
    if ((r = form_get(form, "port", v, sizeof c.port)) != 0) {
        if (r < 0 || !digits(v) || atoi(v) < 1 || atoi(v) > 65535)
            return reply_result(s, slot, "The port should be a number from "
                                "1 to 65535.");
        snprintf(c.port, sizeof c.port, "%d", atoi(v));
    }
    if ((r = form_get(form, "logon", v, sizeof c.logon)) != 0) {
        if (r < 0 || !printable(v))
            return reply_result(s, slot, "The logon text should be plain "
                                "text, under 96 characters.");
        strcpy(c.logon, v);
    }
    if ((r = form_get(form, "terminal", v, sizeof c.terminal)) != 0) {
        if (r < 0 || !v[0] || !all_of(v, "-"))
            return reply_result(s, slot, "The terminal type should be "
                                "something like IBM-DYNAMIC.");
        strcpy(c.terminal, v);
    }
    if ((r = form_get(form, "columns", v, 8)) != 0) {
        int n = atoi(v);
        if (r < 0 || (v[0] && !digits(v)) || (n && (n < 40 || n > 200)))
            return reply_result(s, slot, "The columns should be from 40 to "
                                "200, or automatic.");
        c.columns = n;
    }
    reply_result(s, slot, s->ops.save(s->ops.ctx, &c));
    return 0;
}

static int route(setup_t *s, int slot, const char *method, char *path,
                  const char *body)
{
    char *query = strchr(path, '?');
    if (query)
        *query++ = 0;
    else
        query = "";
    int get = !strcmp(method, "GET"), post = !strcmp(method, "POST");
    if (get && (!strcmp(path, "/") || !strcmp(path, "/index.html"))) {
        reply(s, slot, "200 OK", "text/html; charset=utf-8", setup_page,
              setup_page_len);
        return 0;
    }
    if (get && !strcmp(path, "/api/state"))
        return state(s, slot, query);
    if (!strncmp(path, "/api/", 5) && !post)
        return reply_json(s, slot, "405 Method Not Allowed",
                          "{\"ok\":false,\"error\":\"POST\"}");
    if (!strcmp(path, "/api/code")) {
        if (!s->open && (!s->code[0] || s->tries))
            new_code(s);
        else if (s->code[0])                /* the same code, for longer */
            s->code_until = s->ops.now(s->ops.ctx) + SETUP_CODE_MS;
        return reply_result(s, slot, NULL);
    }
    if (!strcmp(path, "/api/unlock"))
        return unlock(s, slot, body);
    if (!strncmp(path, "/api/", 5) && !unlocked(s, body))
        return reply_json(s, slot, "403 Forbidden",
                          "{\"ok\":false,\"locked\":true,"
                          "\"error\":\"Enter the code from the monitor.\"}");
    char a[80], b[80];
    if (!strcmp(path, "/api/save"))
        return save(s, slot, body);
    if (!strcmp(path, "/api/mode")) {
        if (form_get(body, "mode", a, 24) < 0 || !all_of(a, "@"))
            return reply_result(s, slot, "No such resolution.");
        return reply_result(s, slot, s->ops.try_mode(s->ops.ctx, a));
    }
    if (!strcmp(path, "/api/keep"))
        return reply_result(s, slot, s->ops.keep_mode(s->ops.ctx));
    if (!strcmp(path, "/api/scan")) {
        s->ops.scan(s->ops.ctx);
        return reply_result(s, slot, NULL);
    }
    if (!strcmp(path, "/api/wifi")) {
        int r1 = form_get(body, "ssid", a, 33);
        int r2 = form_get(body, "psk", b, 64);
        if (r1 != 1 || !a[0])
            return reply_result(s, slot, "Which network?");
        if (r2 < 0 || !printable(b) || (b[0] && strlen(b) < 8))
            return reply_result(s, slot, "Wi-Fi passwords are 8 to 63 "
                                "characters.");
        for (const char *p = a; *p; p++)
            if ((unsigned char)*p < 0x20)
                return reply_result(s, slot, "Which network?");
        return reply_result(s, slot, s->ops.wifi(s->ops.ctx, a, b));
    }
    reply(s, slot, "404 Not Found", "text/plain", "Not found\n", 10);
    return 0;
}

static int header_value(const char *head, const char *name, char *out,
                        int size)
{
    size_t nl = strlen(name);
    for (const char *p = strchr(head, '\n'); p; p = strchr(p, '\n')) {
        p++;
        size_t i;
        for (i = 0; i < nl; i++) {
            char c = p[i];
            if (c >= 'A' && c <= 'Z')
                c = (char)(c - 'A' + 'a');
            if (c != name[i])
                break;
        }
        if (i == nl && p[nl] == ':') {
            const char *v = p + nl + 1;
            while (*v == ' ' || *v == '\t')
                v++;
            int n = 0;
            while (v[n] && v[n] != '\r' && v[n] != '\n' && n < size - 1) {
                out[n] = v[n];
                n++;
            }
            out[n] = 0;
            return 1;
        }
    }
    return 0;
}

void setup_input(setup_t *s, int slot, const uint8_t *data, size_t len)
{
    if (slot < 0 || slot >= SETUP_CONNS || !s->conn[slot].used)
        return;
    setup_conn_t *c = &s->conn[slot];
    if (c->len + len > SETUP_IN) {
        reply(s, slot, "413 Too Large", "text/plain", "Too large\n", 10);
        return;
    }
    memcpy(c->in + c->len, data, len);
    c->len += (int)len;
    c->in[c->len] = 0;
    if (memchr(c->in, 0, (size_t)c->len)) {
        reply(s, slot, "400 Bad Request", "text/plain", "Bad request\n", 12);
        return;
    }
    char *end = strstr(c->in, "\r\n\r\n");
    int skip = 4;
    if (!end) {
        end = strstr(c->in, "\n\n");
        skip = 2;
    }
    if (!end)
        return;                             /* more to come */
    char *body = end + skip;
    char cl[16];
    long want = header_value(c->in, "content-length", cl, sizeof cl)
                ? strtol(cl, NULL, 10) : 0;
    if (want < 0 || body + want > c->in + SETUP_IN) {
        reply(s, slot, "413 Too Large", "text/plain", "Too large\n", 10);
        return;
    }
    if (c->in + c->len < body + want)
        return;
    body[want] = 0;
    *end = 0;
    /* "METHOD /path HTTP/1.x" */
    char method[8], path[256];
    if (sscanf(c->in, "%7s %255s", method, path) != 2) {
        reply(s, slot, "400 Bad Request", "text/plain", "Bad request\n", 12);
        return;
    }
    route(s, slot, method, path, body);
}
