/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Tests for the settings file (conf.c) and the setup page's server
 * (setup.c), with a pretend front end.  Run from the top folder. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "conf.h"
#include "setup.h"

static int checks, failures;

#define CHECK(cond) do { checks++; if (!(cond)) { failures++; \
    printf("%s:%d: failed: %s\n", __FILE__, __LINE__, #cond); } } while (0)

/* -- a pretend front end ------------------------------------------------------- */
static char sent[SETUP_CONNS][40000];
static int sent_len[SETUP_CONNS], closed[SETUP_CONNS];
static char code[8];
static int code_calls;
static uint32_t clock_ms = 1000, rnd = 12345;
static kconf_t saved;
static int saves;
static char tried[32], joined[40], joined_psk[80];
static int scans, keeps;

static void f_send(void *c, int slot, const void *d, size_t n)
{
    (void)c;
    memcpy(sent[slot] + sent_len[slot], d, n);
    sent_len[slot] += (int)n;
    sent[slot][sent_len[slot]] = 0;
}
static void f_close(void *c, int slot) { (void)c; closed[slot] = 1; }
static int f_state(void *c, char *out, int size)
{
    (void)c;
    return snprintf(out, (size_t)size, "\"screen\":{\"w\":1920}");
}
static const char *f_save(void *c, const kconf_t *k)
{
    (void)c;
    saved = *k;
    saves++;
    return NULL;
}
static const char *f_try(void *c, const char *m)
{
    (void)c;
    snprintf(tried, sizeof tried, "%s", m);
    return NULL;
}
static const char *f_keep(void *c) { (void)c; keeps++; return NULL; }
static const char *f_wifi(void *c, const char *s, const char *p)
{
    (void)c;
    snprintf(joined, sizeof joined, "%s", s);
    snprintf(joined_psk, sizeof joined_psk, "%s", p);
    return NULL;
}
static void f_scan(void *c) { (void)c; scans++; }
static void f_code(void *c, const char *k)
{
    (void)c;
    snprintf(code, sizeof code, "%s", k);
    code_calls++;
}
static uint32_t f_random(void *c) { (void)c; rnd = rnd * 1103515245 + 12345; return rnd >> 3; }
static uint32_t f_now(void *c) { (void)c; return clock_ms; }

static const setup_ops_t ops = {NULL, f_send, f_close, f_state, f_save, f_try,
                                f_keep, f_wifi, f_scan, f_code, f_random,
                                f_now};
static setup_t s;
static kconf_t conf;

/* one request on a fresh connection; the whole reply */
static const char *request(const char *req)
{
    int slot = setup_accept(&s);
    if (slot < 0)
        return "";
    sent_len[slot] = 0;
    sent[slot][0] = 0;
    closed[slot] = 0;
    setup_input(&s, slot, (const uint8_t *)req, strlen(req));
    static char out[40000];
    strcpy(out, sent[slot]);
    if (!closed[slot])
        setup_closed(&s, slot);
    return out;
}

static const char *post(const char *path, const char *body)
{
    static char req[8000];
    snprintf(req, sizeof req, "POST %s HTTP/1.1\r\nHost: k\r\n"
             "Content-Type: application/x-www-form-urlencoded\r\n"
             "Content-Length: %zu\r\n\r\n%s", path, strlen(body), body);
    return request(req);
}

static const char *body_of(const char *reply)
{
    const char *b = strstr(reply, "\r\n\r\n");
    return b ? b + 4 : "";
}

static char token[40];

static void get_token(void)
{
    post("/api/code", "");
    char body[32];
    snprintf(body, sizeof body, "code=%s", code);
    const char *r = body_of(post("/api/unlock", body));
    const char *t = strstr(r, "\"token\":\"");
    token[0] = 0;
    if (t)
        sscanf(t + 9, "%32[0-9a-f]", token);
}

/* -- conf ------------------------------------------------------------------------- */
static void test_conf(void)
{
    kconf_t c;
    conf_parse(&c, "# comment\n  host = news.example.com  \nport=2323\n"
               "logon = LOGON APPLID(NEWS)\n#columns = 132\n"
               "mode = 1280x720@60\nretry = 0\nsetup_port = 8080\nbogus\n");
    CHECK(!strcmp(c.host, "news.example.com"));
    CHECK(!strcmp(c.port, "2323"));
    CHECK(!strcmp(c.logon, "LOGON APPLID(NEWS)"));
    CHECK(c.columns == 0);
    CHECK(!strcmp(c.mode, "1280x720@60"));
    CHECK(c.retry == 10);
    CHECK(c.setup_port == 8080);
    CHECK(!strcmp(c.terminal, "IBM-DYNAMIC"));

    conf_parse(&c, "");
    CHECK(!strcmp(c.port, "23") && c.setup_port == 80 && !c.host[0]);

    /* writing: in place, the comment becomes the line, unset is commented */
    const char *old = "# top\nhost = a\n\n# the columns\n#columns = 132\n"
                      "logon = X\nmode = 800x600@60\nretry = 5\n";
    conf_parse(&c, old);
    strcpy(c.host, "b.example");
    c.columns = 80;
    c.mode[0] = 0;
    c.logon[0] = 0;
    char out[2000];
    int n = conf_write(&c, old, out, sizeof out);
    CHECK(n > 0 && n == (int)strlen(out));
    CHECK(!strcmp(out, "# top\nhost = b.example\n\n# the columns\n"
                  "columns = 80\nlogon =\n#mode = 800x600@60\nretry = 5\n"
                  "port = 23\nterminal = IBM-DYNAMIC\n"));
    kconf_t back;
    conf_parse(&back, out);
    CHECK(!strcmp(back.host, "b.example") && back.columns == 80
          && !back.logon[0] && !back.mode[0] && back.retry == 5);
    /* and back again: the commented mode line comes back to life */
    strcpy(back.mode, "1024x768");
    back.columns = 0;
    char out2[2000];
    conf_write(&back, out, out2, sizeof out2);
    CHECK(strstr(out2, "\nmode = 1024x768\n") && strstr(out2, "\n#columns = 80\n"));
    CHECK(!strstr(out2, "#mode"));
    /* a key set twice: the second line is commented out */
    conf_parse(&c, "host = a\nhost = b\n");
    CHECK(!strcmp(c.host, "b"));
    strcpy(c.host, "c");
    conf_write(&c, "host = a\nhost = b", out, sizeof out);
    CHECK(!strncmp(out, "host = c\n#host = b\n", 19));
    /* too small */
    CHECK(conf_write(&c, old, out, 20) == -1);
    /* no newline at the end, CR LF */
    conf_parse(&c, "host = x\r\nport = 99");
    CHECK(!strcmp(c.host, "x") && !strcmp(c.port, "99"));
}

/* -- the server ----------------------------------------------------------------------- */
static void test_http(void)
{
    conf_parse(&conf, "host = old.example\nport = 23\nlogon = LOGON\n");
    setup_init(&s, &ops, &conf);

    const char *r = request("GET / HTTP/1.1\r\nHost: k\r\n\r\n");
    CHECK(!strncmp(r, "HTTP/1.1 200 OK\r\n", 17));
    CHECK(strstr(r, "Content-Type: text/html"));
    CHECK(strlen(body_of(r)) == setup_page_len);
    char cl[64];
    snprintf(cl, sizeof cl, "Content-Length: %u\r\n", setup_page_len);
    CHECK(strstr(r, cl));

    /* a byte at a time */
    int slot = setup_accept(&s);
    sent_len[slot] = 0;
    closed[slot] = 0;
    const char *req = "GET /api/state HTTP/1.0\n\n";
    for (const char *p = req; *p; p++) {
        CHECK(!closed[slot] || !p[0]);
        setup_input(&s, slot, (const uint8_t *)p, 1);
    }
    CHECK(closed[slot] && strstr(sent[slot], "\"unlocked\":false"));
    CHECK(!strstr(sent[slot], "\"conf\""));
    CHECK(!strstr(sent[slot], "old.example"));

    CHECK(strstr(request("GET /nothing HTTP/1.1\r\n\r\n"), "404"));
    CHECK(strstr(request("GET /api/save HTTP/1.1\r\n\r\n"), "405"));
    CHECK(strstr(request("garbage\r\n\r\n"), "400"));
    char big[6000];
    memset(big, 'a', sizeof big - 1);
    big[sizeof big - 1] = 0;
    CHECK(strstr(post("/api/save", big), "413"));
    CHECK(strstr(request("POST /api/save HTTP/1.1\r\nContent-Length: "
                         "99999\r\n\r\n"), "413"));

    /* a body still on its way: nothing yet */
    slot = setup_accept(&s);
    sent_len[slot] = 0;
    closed[slot] = 0;
    const char *head = "POST /api/code HTTP/1.1\r\nContent-Length: 4\r\n\r\nab";
    setup_input(&s, slot, (const uint8_t *)head, strlen(head));
    CHECK(sent_len[slot] == 0 && !closed[slot]);
    setup_input(&s, slot, (const uint8_t *)"cd", 2);
    CHECK(closed[slot]);

    /* all four connections busy */
    for (int i = 0; i < SETUP_CONNS; i++)
        CHECK(setup_accept(&s) == i);
    CHECK(setup_accept(&s) == -1);
    for (int i = 0; i < SETUP_CONNS; i++)
        setup_closed(&s, i);
}

static void test_lock(void)
{
    conf_parse(&conf, "host = old.example\nport = 23\n");
    setup_init(&s, &ops, &conf);
    code[0] = 0;

    /* locked */
    const char *r = post("/api/save", "host=evil.example");
    CHECK(strstr(r, "403") && strstr(r, "\"locked\":true"));
    CHECK(saves == 0);
    CHECK(strstr(body_of(post("/api/unlock", "code=0000")), "run out"));

    /* the code */
    int calls = code_calls;
    CHECK(strstr(post("/api/code", ""), "\"ok\":true"));
    CHECK(code_calls == calls + 1 && strlen(code) == 4);
    char first[8];
    strcpy(first, code);
    post("/api/code", "");                  /* the same one, not a new one */
    CHECK(code_calls == calls + 1 && !strcmp(code, first));
    CHECK(strstr(body_of(request("GET /api/state HTTP/1.1\r\n\r\n")),
                 "\"code\":true"));

    /* wrong four times, then a new code */
    char wrong[16];
    snprintf(wrong, sizeof wrong, "code=%04d", (atoi(code) + 1) % 10000);
    for (int i = 0; i < SETUP_TRIES - 1; i++)
        CHECK(strstr(body_of(post("/api/unlock", wrong)), "\"Wrong code.\""));
    CHECK(strstr(body_of(post("/api/unlock", wrong)), "new one"));
    CHECK(code_calls == calls + 2);
    /* asking again after a wrong try makes a new one too */
    post("/api/unlock", "code=xyz");
    post("/api/code", "");
    CHECK(code_calls == calls + 3);

    /* right */
    get_token();
    CHECK(strlen(token) == 32);
    CHECK(code[0] == 0);                    /* off the screen */
    CHECK(strstr(body_of(post("/api/unlock", "code=1234")), "run out"));

    char q[100];
    snprintf(q, sizeof q, "GET /api/state?t=%s HTTP/1.1\r\n\r\n", token);
    r = body_of(request(q));
    CHECK(strstr(r, "\"unlocked\":true"));
    CHECK(strstr(r, "\"conf\":{\"host\":\"old.example\",\"port\":\"23\""));
    CHECK(strstr(r, ",\"screen\":{\"w\":1920}}"));

    /* the wrong token, and an expired one */
    CHECK(strstr(post("/api/scan", "t=00000000000000000000000000000000"),
                 "403"));
    CHECK(strstr(post("/api/scan", "t=abc"), "403"));
    char b[200];
    snprintf(b, sizeof b, "t=%s", token);
    CHECK(strstr(post("/api/scan", b), "\"ok\":true") && scans == 1);
    clock_ms += SETUP_TOKEN_MS - 1000;      /* used: good for longer */
    CHECK(strstr(post("/api/scan", b), "\"ok\":true"));
    clock_ms += SETUP_TOKEN_MS + 1;
    CHECK(strstr(post("/api/scan", b), "403"));

    /* the code runs out by itself */
    post("/api/code", "");
    CHECK(code[0]);
    clock_ms += SETUP_CODE_MS - 1;
    setup_poll(&s);
    CHECK(code[0]);
    clock_ms += 2;
    setup_poll(&s);
    CHECK(!code[0]);
}

static void test_save(void)
{
    conf_parse(&conf, "host = old.example\nport = 23\nlogon = LOGON\n");
    setup_init(&s, &ops, &conf);
    get_token();
    char b[600];
    const char *r;
#define SAVE(fields) (snprintf(b, sizeof b, "t=%s&%s", token, fields), \
                      body_of(post("/api/save", b)))
    saves = 0;
    r = SAVE("host=news.example.org&port=2323&logon=LOGON+APPLID%28NEWS%29"
             "&terminal=IBM-3278-2-E&columns=132");
    CHECK(strstr(r, "\"ok\":true") && saves == 1);
    CHECK(!strcmp(saved.host, "news.example.org"));
    CHECK(!strcmp(saved.port, "2323"));
    CHECK(!strcmp(saved.logon, "LOGON APPLID(NEWS)"));
    CHECK(!strcmp(saved.terminal, "IBM-3278-2-E"));
    CHECK(saved.columns == 132);
    /* only what is sent changes */
    r = SAVE("columns=0");
    CHECK(strstr(r, "\"ok\":true") && saved.columns == 0
          && !strcmp(saved.host, "old.example"));
    /* bad values */
    CHECK(strstr(SAVE("port=0"), "1 to 65535"));
    CHECK(strstr(SAVE("port=65536"), "1 to 65535"));
    CHECK(strstr(SAVE("port=23x"), "1 to 65535"));
    CHECK(strstr(SAVE("host=a+b"), "name or"));
    CHECK(strstr(SAVE("host="), "name or"));
    CHECK(strstr(SAVE("host=a%0Ab"), "name or"));
    CHECK(strstr(SAVE("logon=a%0Aport%3D1"), "plain text"));
    CHECK(strstr(SAVE("logon=a%00b"), "plain text"));
    CHECK(strstr(SAVE("logon=caf%C3%A9"), "plain text"));
    CHECK(strstr(SAVE("terminal=IBM 3278"), "terminal"));
    CHECK(strstr(SAVE("columns=20"), "40 to 200"));
    CHECK(strstr(SAVE("columns=-80"), "40 to 200"));
    char longhost[300] = "host=";
    memset(longhost + 5, 'a', 200);
    longhost[205] = 0;
    CHECK(strstr(SAVE(longhost), "name or"));
    CHECK(saves == 2);
    /* IPv6 and a numeric host are fine */
    CHECK(strstr(SAVE("host=2001%3Adb8%3A%3A1"), "\"ok\":true"));
    CHECK(!strcmp(saved.host, "2001:db8::1"));

    /* resolution, Wi-Fi */
    snprintf(b, sizeof b, "t=%s&mode=1280x720%%4060", token);
    CHECK(strstr(body_of(post("/api/mode", b)), "\"ok\":true"));
    CHECK(!strcmp(tried, "1280x720@60"));
    snprintf(b, sizeof b, "t=%s&mode=", token);
    CHECK(strstr(body_of(post("/api/mode", b)), "\"ok\":true") && !tried[0]);
    snprintf(b, sizeof b, "t=%s&mode=1280x720;rm", token);
    CHECK(strstr(body_of(post("/api/mode", b)), "No such"));
    snprintf(b, sizeof b, "t=%s", token);
    CHECK(strstr(body_of(post("/api/keep", b)), "\"ok\":true") && keeps == 1);
    snprintf(b, sizeof b, "t=%s&ssid=Home+Net&psk=correct+horse", token);
    CHECK(strstr(body_of(post("/api/wifi", b)), "\"ok\":true"));
    CHECK(!strcmp(joined, "Home Net") && !strcmp(joined_psk, "correct horse"));
    snprintf(b, sizeof b, "t=%s&ssid=Cafe&psk=", token);
    CHECK(strstr(body_of(post("/api/wifi", b)), "\"ok\":true")
          && !joined_psk[0]);
    snprintf(b, sizeof b, "t=%s&ssid=Home&psk=short", token);
    CHECK(strstr(body_of(post("/api/wifi", b)), "8 to 63"));
    snprintf(b, sizeof b, "t=%s&psk=longenough", token);
    CHECK(strstr(body_of(post("/api/wifi", b)), "Which network"));
    snprintf(b, sizeof b, "t=%s&ssid=a%%01b&psk=longenough", token);
    CHECK(strstr(body_of(post("/api/wifi", b)), "Which network"));

    /* the kiosk's own hotspot: no code */
    s.open = 1;
    CHECK(strstr(body_of(post("/api/save", "port=99")), "\"ok\":true"));
    CHECK(!strcmp(saved.port, "99"));
    CHECK(strstr(body_of(request("GET /api/state HTTP/1.1\r\n\r\n")),
                 "\"open\":true,\"unlocked\":true"));
}

static void test_json(void)
{
    char out[64];
    CHECK(setup_json_str(out, sizeof out, "a\"b\\c\nd") == 16);
    CHECK(!strcmp(out, "\"a\\\"b\\\\c\\u000ad\""));
    CHECK(setup_json_str(out, 8, "abcdefghij") == 7 && !strcmp(out, "\"abcde\""));
    CHECK(setup_json_str(out, 2, "abc") == 0 && !out[0]);
    CHECK(setup_json_str(out, 9, "ab\ncd") == 4 && !strcmp(out, "\"ab\""));
}

static void test_page(void)
{
    FILE *f = fopen("src/setup.html", "rb");
    CHECK(f != NULL);
    if (!f)
        return;
    static char page[100000];
    size_t n = fread(page, 1, sizeof page, f);
    fclose(f);
    /* src/setup_page.c is made from it: make data */
    CHECK(n == setup_page_len && !memcmp(page, setup_page, n));
}

int main(void)
{
    test_conf();
    test_http();
    test_lock();
    test_save();
    test_json();
    test_page();
    printf("%d checks, %d failed\n", checks, failures);
    return failures != 0;
}
