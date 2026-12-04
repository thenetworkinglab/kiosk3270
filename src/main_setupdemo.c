/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The setup page on any computer, with a pretend monitor and Wi-Fi, to
 * work on the page:  kiosk3270-setupdemo [-o] [PORT [SETTINGS-FILE]]
 * (-o: as on the kiosk's own hotspot, no code).  What the monitor would
 * show is printed instead. */
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "setup.h"

static kconf_t cf;
static const char *path;
static int client[SETUP_CONNS];
static const char *modes[] = {"1920x1080@60", "1920x1080@50", "1280x1024@75",
                              "1280x1024@60", "1280x720@60", "1024x768@60",
                              "800x600@60"};
static int cur, trial = -1, trial_prev;
static time_t trial_until;
static char joining[33];
static time_t join_done, scan_done;

static void op_send(void *c, int slot, const void *d, size_t n)
{
    (void)c;
    while (n) {
        ssize_t k = send(client[slot], d, n, 0);
        if (k <= 0)
            return;
        d = (const char *)d + k;
        n -= (size_t)k;
    }
}

static void op_close(void *c, int slot)
{
    (void)c;
    close(client[slot]);
    client[slot] = -1;
}

#define J(...) (n += snprintf(out + n, (size_t)(size - n), __VA_ARGS__))
#define JS(s) (n += setup_json_str(out + n, size - n, (s)))

static int op_state(void *c, char *out, int size)
{
    (void)c;
    int n = 0, w, h;
    sscanf(modes[cur], "%dx%d", &w, &h);
    int cols = w * 3 >= h * 4 + h / 2 ? 132 : 80;
    int cw = w / cols, ch = (cw * 2000 + 540) / 1080;
    J("\"screen\":{\"w\":%d,\"h\":%d,\"rows\":%d,\"cols\":%d,\"live\":true,"
      "\"trial\":%d,\"modes\":[", w, h, h / ch, cols,
      trial >= 0 ? (int)(trial_until - time(NULL)) : 0);
    for (int i = 0; i < 7; i++)
        J("%s{\"name\":\"%s\",\"preferred\":%s}", i ? "," : "", modes[i],
          i == 0 ? "true" : "false");
    J("]},\"wifi\":{\"name\":\"kiosk3270.local\",\"addr\":\"192.0.2.61\","
      "\"ssid\":\"Example\",\"hotspot\":false,\"busy\":");
    char busy[80] = "";
    if (joining[0])
        snprintf(busy, sizeof busy, "Joining %s...", joining);
    else if (scan_done > time(NULL))
        strcpy(busy, "Looking for networks...");
    JS(busy);
    J(",\"message\":\"\",\"ok\":true,\"nets\":["
      "{\"ssid\":\"Example\",\"signal\":82,\"secure\":true},"
      "{\"ssid\":\"Example-Guest\",\"signal\":64,\"secure\":false},"
      "{\"ssid\":\"Neighbour's \\\"Wi-Fi\\\"\",\"signal\":31,\"secure\":true}"
      "]},\"host\":{\"state\":");
    char st[200];
    snprintf(st, sizeof st, "Connected to %s port %s.", cf.host, cf.port);
    JS(st);
    J("}");
    return n;
}

static const char *write_conf(const kconf_t *c)
{
    static char old[16384], out[20000];
    FILE *f = fopen(path, "r");
    size_t n = f ? fread(old, 1, sizeof old - 1, f) : 0;
    if (f)
        fclose(f);
    old[n] = 0;
    int len = conf_write(c, old, out, sizeof out);
    f = fopen(path, "w");
    if (len < 0 || !f)
        return "Couldn't write the settings file.";
    fwrite(out, 1, (size_t)len, f);
    fclose(f);
    cf = *c;
    printf("monitor: reconnecting to %s port %s, %d columns\n", cf.host,
           cf.port, cf.columns);
    return NULL;
}

static const char *op_save(void *c, const kconf_t *k) { (void)c; return write_conf(k); }

static const char *op_try(void *c, const char *m)
{
    (void)c;
    int i = -1;
    for (int j = 0; j < 7; j++)
        if (!strcmp(modes[j], m) || (!m[0] && j == 0))
            i = j;
    if (i < 0)
        return "The monitor doesn't offer that resolution.";
    if (i == cur && trial < 0)
        return "That's the resolution already.";
    if (trial < 0)
        trial_prev = cur;
    cur = trial = i;
    trial_until = time(NULL) + 15;
    printf("monitor: now %s; keep it within 15 s\n", modes[i]);
    return NULL;
}

static const char *op_keep(void *c)
{
    (void)c;
    if (trial < 0)
        return "There's no new resolution to keep.";
    kconf_t k = cf;
    snprintf(k.mode, sizeof k.mode, "%s", trial == 0 ? "" : modes[trial]);
    trial = -1;
    return write_conf(&k);
}

static const char *op_wifi(void *c, const char *ssid, const char *psk)
{
    (void)c;
    printf("monitor: joining %s (password %zu characters)\n", ssid,
           strlen(psk));
    snprintf(joining, sizeof joining, "%s", ssid);
    join_done = time(NULL) + 5;
    return NULL;
}

static void op_scan(void *c) { (void)c; scan_done = time(NULL) + 3; }

static void op_code(void *c, const char *code)
{
    (void)c;
    printf(code[0] ? "monitor: setup code %s\n" : "monitor: code off%s\n",
           code);
    fflush(stdout);
}

static uint32_t op_random(void *c) { (void)c; return (uint32_t)rand(); }

static uint32_t op_now(void *c)
{
    (void)c;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

int main(int argc, char **argv)
{
    int open_mode = 0;
    if (argc > 1 && !strcmp(argv[1], "-o")) {
        open_mode = 1;
        argv++;
        argc--;
    }
    int port = argc > 1 ? atoi(argv[1]) : 8080;
    path = argc > 2 ? argv[2] : "setupdemo.conf";
    FILE *f = fopen(path, "r");
    static char text[16384];
    size_t n = f ? fread(text, 1, sizeof text - 1, f) : 0;
    if (f)
        fclose(f);
    text[n] = 0;
    conf_parse(&cf, text);
    srand((unsigned)time(NULL));
    signal(SIGPIPE, SIG_IGN);

    static const setup_ops_t ops = {NULL, op_send, op_close, op_state,
                                    op_save, op_try, op_keep, op_wifi,
                                    op_scan, op_code, op_random, op_now};
    static setup_t s;
    setup_init(&s, &ops, &cf);
    s.open = open_mode;
    for (int i = 0; i < SETUP_CONNS; i++)
        client[i] = -1;
    int lf = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    setsockopt(lf, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(0x7F000001);         /* 127.0.0.1 */
    if (bind(lf, (struct sockaddr *)&a, sizeof a) < 0 || listen(lf, 8) < 0) {
        perror("kiosk3270-setupdemo");
        return 1;
    }
    printf("setup page on http://127.0.0.1:%d/ (settings in %s)\n", port,
           path);
    fflush(stdout);
    for (;;) {
        struct pollfd p[1 + SETUP_CONNS];
        int np = 0, at[SETUP_CONNS];
        p[np++] = (struct pollfd){lf, POLLIN, 0};
        for (int i = 0; i < SETUP_CONNS; i++) {
            at[i] = -1;
            if (client[i] >= 0) {
                at[i] = np;
                p[np++] = (struct pollfd){client[i], POLLIN, 0};
            }
        }
        poll(p, (nfds_t)np, 250);
        setup_poll(&s);
        if (trial >= 0 && time(NULL) >= trial_until) {
            cur = trial_prev;
            trial = -1;
            printf("monitor: back to %s\n", modes[cur]);
        }
        if (joining[0] && time(NULL) >= join_done) {
            printf("monitor: joined %s\n", joining);
            joining[0] = 0;
        }
        fflush(stdout);
        if (p[0].revents & POLLIN) {
            int fd = accept(lf, NULL, NULL);
            int slot = fd >= 0 ? setup_accept(&s) : -1;
            if (slot < 0 && fd >= 0)
                close(fd);
            else if (slot >= 0)
                client[slot] = fd;
        }
        for (int i = 0; i < SETUP_CONNS; i++) {
            if (at[i] < 0 || !p[at[i]].revents || client[i] < 0)
                continue;
            char buf[2048];
            ssize_t k = recv(client[i], buf, sizeof buf, 0);
            if (k > 0) {
                setup_input(&s, i, (const uint8_t *)buf, (size_t)k);
            } else if (k == 0 || errno != EINTR) {
                op_close(NULL, i);
                setup_closed(&s, i);
            }
        }
    }
}
