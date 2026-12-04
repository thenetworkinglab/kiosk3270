/* SPDX-License-Identifier: GPL-3.0-or-later */
/* kiosk3270 for Linux (Raspberry Pi OS Lite): a TN3270 screen drawn
 * straight to the display at the monitor's own resolution, with no
 * desktop.  Settings come from a small text file (see kiosk3270.conf)
 * and from the setup page it serves (http://<name>.local/); with no
 * Wi-Fi at boot it starts a Wi-Fi network of its own for that page. */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <linux/kd.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "charset.h"
#include "conf.h"
#include "linux_display.h"
#include "linux_wifi.h"
#include "render.h"
#include "setup.h"
#include "tn3270.h"

#define DEFAULT_CONF "/boot/firmware/kiosk3270.conf"
#define HOTSPOT_AFTER_MS 60000      /* no network this long after start */
#define TRIAL_MS 15000              /* to keep a new resolution */
#define CLIENT_MS 10000             /* a setup page request, at most */

static kconf_t cf;
static const char *conf_path = DEFAULT_CONF;
static tn_t tn;
static render_t rd;
static disp_t disp;
static fb_t draw;
static setup_t setup;
static wifi_t wifi;
static volatile sig_atomic_t stopping;
static int tty = -1, urandom = -1;

/* the host connection */
enum { C_IDLE, C_CONNECTING, C_UP };
static int cstate = C_IDLE, sock = -1;
static uint32_t next_try, connect_deadline;
static char host_state[160];
static int rows, cols;

/* the setup page */
static int listen_fd = -1;
static int client[SETUP_CONNS];
static uint32_t client_since[SETUP_CONNS];
static char code_shown[8];
static int trial, trial_prev;
static uint32_t trial_until;
static char trial_name[24];
static unsigned overlay_version, wifi_seen;
static char overlay_now[RENDER_OVERLAY_LINES][RENDER_OVERLAY_COLS + 1];
static int overlay_lines;
static uint32_t wifi_message_until;
static char wifi_message_seen[160];

static void on_signal(int s) { (void)s; stopping = 1; }

static uint32_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

static int after(uint32_t t, uint32_t now) { return (int32_t)(now - t) >= 0; }

static uint32_t random32(void)
{
    uint32_t r = 0;
    if (urandom < 0 || read(urandom, &r, sizeof r) != (ssize_t)sizeof r)
        r = (uint32_t)rand() ^ now_ms();
    return r;
}

/* -- settings ------------------------------------------------------------------- */
static void load_conf(void)
{
    static char text[16384];
    FILE *f = fopen(conf_path, "r");
    size_t n = 0;
    if (f) {
        n = fread(text, 1, sizeof text - 1, f);
        fclose(f);
    } else {
        fprintf(stderr, "kiosk3270: %s: %s\n", conf_path, strerror(errno));
    }
    text[n] = 0;
    conf_parse(&cf, text);
}

static const char *save_conf(const kconf_t *c)
{
    static char old[16384], out[20000];
    FILE *f = fopen(conf_path, "r");
    size_t n = 0;
    if (f) {
        n = fread(old, 1, sizeof old - 1, f);
        fclose(f);
    }
    old[n] = 0;
    int len = conf_write(c, old, out, sizeof out);
    if (len < 0)
        return "The settings file is too big.";
    char tmp[300];
    snprintf(tmp, sizeof tmp, "%s.new", conf_path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        return "Couldn't write the settings file.";
    int bad = write(fd, out, (size_t)len) != len || fsync(fd) < 0;
    close(fd);
    if (bad || rename(tmp, conf_path) < 0) {
        unlink(tmp);
        return "Couldn't write the settings file.";
    }
    sync();
    return NULL;
}

/* -- where to find the setup page ------------------------------------------------------ */
static int address(char *out, size_t size)
{
    struct ifaddrs *ifa, *i;
    out[0] = 0;
    if (getifaddrs(&ifa) < 0)
        return 0;
    for (i = ifa; i; i = i->ifa_next)
        if (i->ifa_addr && i->ifa_addr->sa_family == AF_INET
                && !(i->ifa_flags & IFF_LOOPBACK) && (i->ifa_flags & IFF_UP)) {
            inet_ntop(AF_INET,
                      &((struct sockaddr_in *)(void *)i->ifa_addr)->sin_addr,
                      out, (socklen_t)size);
            break;
        }
    freeifaddrs(ifa);
    return out[0] != 0;
}

static void page_url(char *out, size_t size, const char *host)
{
    if (cf.setup_port == 80)
        snprintf(out, size, "http://%s/", host);
    else
        snprintf(out, size, "http://%s:%d/", host, cf.setup_port);
}

static void local_name(char *out, size_t size)
{
    char h[64] = "";
    gethostname(h, sizeof h - 1);
    h[sizeof h - 1] = 0;
    snprintf(out, size, "%s.local", h[0] ? h : "kiosk3270");
}

/* -- screens of our own, drawn as a 3270 screen ------------------------------------------- */
static char msg1[160], msg2[160];

/* Our own screens can stay up for hours while the host is away, so they
 * move to a new place now and then, so as not to burn into the monitor.
 * The place is a fraction (0-1000) of the room left; the message keeps to
 * one half of the screen and the setup box, if any, to the other. */
#define DRIFT_MS 60000
static int drift_x = 500, drift_y = 250;
static uint32_t drift_at;

static void drift(uint32_t now)
{
    uint32_t r = random32() % 701;
    drift_at = now;
    drift_x = (int)(random32() % 1001);
    drift_y = (int)(r <= 350 ? r : r + 299);    /* 0-350 or 650-999 */
}

static int msg_len(const char *s)
{
    int n = (int)strlen(s);
    return n > tn.cols - 4 ? tn.cols - 4 : n;
}

/* s centred on column mid, but kept on the screen */
static void put_line(int row, const char *s, int fg, int mid)
{
    int n = msg_len(s);
    if (n <= 0 || row < 0 || row >= tn.rows)
        return;
    int x = mid - n / 2;
    if (x > tn.cols - n)
        x = tn.cols - n;
    if (x < 0)
        x = 0;
    int at = row * tn.cols + x;
    for (int i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        tn.buf[at + i].ch = c < 0x80 ? ascii_to_ebcdic[c] : 0x40;
        tn.buf[at + i].fg = (uint8_t)fg;
    }
}

static void draw_message(void)
{
    tn.rows = tn.alt_rows;
    tn.cols = tn.alt_cols;
    memset(tn.buf, 0, sizeof(tn_cell_t) * (size_t)(tn.rows * tn.cols));
    char line[260] = "";
    if (listen_fd >= 0) {
        char name[80], addr[64], a[120], b[120];
        local_name(name, sizeof name);
        page_url(a, sizeof a, name);
        if (address(addr, sizeof addr)) {
            page_url(b, sizeof b, addr);
            snprintf(line, sizeof line, "Settings: %s  or  %s", a, b);
        } else {
            snprintf(line, sizeof line, "Settings: %s (no network yet)", a);
        }
    }
    int wide = msg_len(msg1), h = line[0] ? 6 : 3;
    if (msg_len(msg2) > wide)
        wide = msg_len(msg2);
    if (msg_len(line) > wide)
        wide = msg_len(line);
    int top = tn.rows > h ? (tn.rows - h) * drift_y / 1000 : 0;
    int room = tn.cols - 4 - wide;
    int mid = 2 + wide / 2 + (room > 0 ? room * drift_x / 1000 : 0);
    put_line(top, msg1, TN_YELLOW, mid);
    put_line(top + 2, msg2, TN_TURQUOISE, mid);
    put_line(top + 5, line, TN_GREEN, mid);
    tn.version++;
}

static void message(const char *line1, const char *line2)
{
    snprintf(msg1, sizeof msg1, "%s", line1);
    snprintf(msg2, sizeof msg2, "%s", line2 ? line2 : "");
    snprintf(host_state, sizeof host_state, "%s%s%s", line1,
             line2 && line2[0] ? " " : "", line2 ? line2 : "");
    draw_message();
}

/* -- the host -------------------------------------------------------------------------------- */
static void sock_send(void *ctx, const uint8_t *d, size_t n)
{
    (void)ctx;
    while (n && sock >= 0) {
        ssize_t k = send(sock, d, n, MSG_NOSIGNAL);
        if (k < 0 && errno == EINTR)
            continue;
        if (k < 0 && errno == EAGAIN) {
            struct pollfd p = {sock, POLLOUT, 0};
            if (poll(&p, 1, 2000) > 0)
                continue;
        }
        if (k <= 0)
            return;
        d += k;
        n -= (size_t)k;
    }
}

static void geometry(void)
{
    cols = cf.columns ? cf.columns
                      : (disp.w * 3 >= disp.h * 4 + disp.h / 2 ? 132 : 80);
    if (cols > disp.w / 4)
        cols = disp.w / 4;
    rows = cf.rows;
    if (!rows)
        render_fit(disp.w, disp.h, cols, &rows);
    if (rows < 12)
        rows = 12;
    if (rows * cols > TN_MAX_CELLS)
        rows = TN_MAX_CELLS / cols;
    if (rows > disp.h / 6)
        rows = disp.h / 6;
}

static void hang_up(void)
{
    if (sock >= 0)
        close(sock);
    sock = -1;
    cstate = C_IDLE;
}

/* start again from scratch: the size, the settings or the mode changed */
static void reconnect(void)
{
    hang_up();
    geometry();
    tn_init(&tn, cf.terminal, rows, cols, sock_send, NULL);
    next_try = now_ms();
    fprintf(stderr, "kiosk3270: %dx%d display: %d rows x %d columns; host %s "
            "port %s\n", disp.w, disp.h, rows, cols,
            cf.host[0] ? cf.host : "(none)", cf.port);
}

static void where(char *out, size_t size)
{
    snprintf(out, size, "%s port %s", cf.host, cf.port);
}

static void start_connect(void)
{
    char w[200];
    where(w, sizeof w);
    if (!cf.host[0]) {
        message("No host is set", "");
        next_try = now_ms() + 5000;
        return;
    }
    message("Connecting to", w);
    struct addrinfo hints = {0}, *res = NULL;
    hints.ai_socktype = SOCK_STREAM;
    int e = getaddrinfo(cf.host, cf.port, &hints, &res);
    if (e || !res) {
        message("Can't find", w);
        next_try = now_ms() + (uint32_t)cf.retry * 1000;
        return;
    }
    sock = socket(res->ai_family, res->ai_socktype | SOCK_CLOEXEC,
                  res->ai_protocol);
    if (sock >= 0) {
        fcntl(sock, F_SETFL, O_NONBLOCK);
        if (connect(sock, res->ai_addr, res->ai_addrlen) == 0
                || errno == EINPROGRESS) {
            cstate = C_CONNECTING;
            connect_deadline = now_ms() + 10000;
        } else {
            hang_up();
        }
    }
    freeaddrinfo(res);
    if (cstate != C_CONNECTING) {
        message("Can't reach", w);
        next_try = now_ms() + (uint32_t)cf.retry * 1000;
    }
}

static void connected(int ok)
{
    char w[200];
    where(w, sizeof w);
    if (!ok) {
        hang_up();
        message("Can't reach", w);
        next_try = now_ms() + (uint32_t)cf.retry * 1000;
        return;
    }
    cstate = C_UP;
    tn_init(&tn, cf.terminal, rows, cols, sock_send, NULL);
    tn_set_logon(&tn, cf.logon);
    snprintf(host_state, sizeof host_state, "Connected to %s.", w);
    fprintf(stderr, "kiosk3270: connected to %s\n", w);
}

/* -- the display ------------------------------------------------------------------------ */
static int new_canvas(void)
{
    free(draw.pix);
    draw.pix = calloc((size_t)disp.w * (size_t)disp.h, 4);
    draw.w = disp.w;
    draw.h = disp.h;
    draw.stride = disp.w;
    rd.valid = 0;
    return draw.pix ? 0 : -1;
}

static void update_overlay(void)
{
    char l[RENDER_OVERLAY_LINES][RENDER_OVERLAY_COLS + 1];
    int n = 0;
    uint32_t now = now_ms();
#define LINE(...) snprintf(l[n++], sizeof l[0], __VA_ARGS__)
    if (strcmp(wifi.message, wifi_message_seen)) {
        snprintf(wifi_message_seen, sizeof wifi_message_seen, "%s",
                 wifi.message);
        wifi_message_until = now + 20000;
    }
    if (trial) {
        int left = (int)(trial_until - now + 999) / 1000;
        LINE("This is %s", disp.modes[disp.cur].name);
        LINE("Keep it? Press \"Keep it\" on the setup page.");
        LINE("Going back in %d s.", left < 0 ? 0 : left);
    } else if (code_shown[0]) {
        LINE("Setup code: %s", code_shown);
        LINE("Enter it on the setup page.");
    } else if (wifi.busy[0] && strncmp(wifi.busy, "Looking", 7)) {
        LINE("Wi-Fi");
        LINE("%s", wifi.busy);
    } else if (wifi.message[0] && !after(wifi_message_until, now)) {
        LINE("Wi-Fi");
        LINE("%.58s", wifi.message);
        if (strlen(wifi.message) > 58)
            LINE("%.58s", wifi.message + 58);
        if (wifi.message_ok) {
            char addr[64], url[100];
            if (address(addr, sizeof addr)) {
                page_url(url, sizeof url, addr);
                LINE("Setup page: %s", url);
            }
        }
    } else if (wifi.hotspot) {
        char addr[64], url[100];
        if (!address(addr, sizeof addr))
            strcpy(addr, "10.42.0.1");
        page_url(url, sizeof url, addr);
        LINE("Set up this screen:");
        LINE("1. Join the Wi-Fi network %s", wifi.hs_ssid);
        LINE("   with the password %s", wifi.hs_psk);
        LINE("2. Open %s", url);
    }
#undef LINE
    if (n != overlay_lines || memcmp(l, overlay_now, sizeof l[0] * (size_t)n)) {
        memcpy(overlay_now, l, sizeof l[0] * (size_t)n);
        overlay_lines = n;
        const char *p[RENDER_OVERLAY_LINES];
        for (int i = 0; i < n; i++)
            p[i] = overlay_now[i];
        render_overlay(&rd, p, n);
        overlay_version++;
    }
}

static void end_trial(int keep)
{
    if (!keep && trial) {
        disp_set(&disp, trial_prev);
        new_canvas();
        reconnect();
    }
    trial = 0;
}

/* -- the setup page's side ------------------------------------------------------------------- */
static void op_send(void *ctx, int slot, const void *data, size_t len)
{
    (void)ctx;
    const char *d = data;
    while (len && client[slot] >= 0) {
        ssize_t k = send(client[slot], d, len, MSG_NOSIGNAL);
        if (k < 0 && errno == EINTR)
            continue;
        if (k <= 0)
            return;
        d += k;
        len -= (size_t)k;
    }
}

static void op_close(void *ctx, int slot)
{
    (void)ctx;
    if (client[slot] >= 0)
        close(client[slot]);
    client[slot] = -1;
}

#define J(...) (n += snprintf(out + n, (size_t)(size - n), __VA_ARGS__))
#define JS(s) (n += setup_json_str(out + n, size - n, (s)))

static int op_state(void *ctx, char *out, int size)
{
    (void)ctx;
    int n = 0;
    J("\"screen\":{\"w\":%d,\"h\":%d,\"rows\":%d,\"cols\":%d,\"live\":%s,"
      "\"trial\":%d,\"modes\":[", disp.w, disp.h, rows, cols,
      disp.drm ? "true" : "false",
      trial ? (int)(trial_until - now_ms() + 999) / 1000 : 0);
    for (int i = 0; i < disp.nmodes && n < size - 100; i++) {
        J("%s{\"name\":", i ? "," : "");
        JS(disp.modes[i].name);
        J(",\"preferred\":%s}", disp.modes[i].preferred ? "true" : "false");
    }
    char name[80], addr[64];
    local_name(name, sizeof name);
    address(addr, sizeof addr);
    J("]},\"wifi\":{\"name\":");
    JS(name);
    J(",\"addr\":");
    JS(addr);
    J(",\"ssid\":");
    JS(wifi.hotspot ? wifi.hs_ssid : wifi.ssid);
    J(",\"hotspot\":%s,\"busy\":", wifi.hotspot ? "true" : "false");
    JS(wifi.busy);
    J(",\"message\":");
    JS(wifi.message);
    J(",\"ok\":%s,\"nets\":[", wifi.message_ok ? "true" : "false");
    for (int i = 0; i < wifi.nnets && n < size - 200; i++) {
        J("%s{\"ssid\":", i ? "," : "");
        JS(wifi.nets[i].ssid);
        J(",\"signal\":%d,\"secure\":%s}", wifi.nets[i].signal,
          wifi.nets[i].secure ? "true" : "false");
    }
    J("]},\"host\":{\"state\":");
    JS(host_state);
    J("}");
    return n < size ? n : -1;
}

static const char *op_save(void *ctx, const kconf_t *c)
{
    (void)ctx;
    kconf_t next = cf;
    memcpy(next.host, c->host, sizeof next.host);
    memcpy(next.port, c->port, sizeof next.port);
    memcpy(next.logon, c->logon, sizeof next.logon);
    memcpy(next.terminal, c->terminal, sizeof next.terminal);
    next.columns = c->columns;
    const char *err = save_conf(&next);
    if (err)
        return err;
    cf = next;
    reconnect();
    return NULL;
}

static const char *op_try_mode(void *ctx, const char *mode)
{
    (void)ctx;
    if (!disp.drm)
        return "This display can't change resolution while it runs.";
    int i = disp_find(&disp, mode);
    if (i < 0)
        return "The monitor doesn't offer that resolution.";
    int prev = trial ? trial_prev : disp.cur;
    if (i == disp.cur && !trial)
        return "That's the resolution already.";
    if (disp_set(&disp, i) < 0)
        return "The monitor wouldn't take that resolution.";
    if (new_canvas() < 0) {
        disp_set(&disp, prev);
        new_canvas();
        return "Not enough memory for that resolution.";
    }
    trial = 1;
    trial_prev = prev;
    trial_until = now_ms() + TRIAL_MS;
    snprintf(trial_name, sizeof trial_name, "%s", mode);
    reconnect();
    return NULL;
}

static const char *op_keep_mode(void *ctx)
{
    (void)ctx;
    if (!trial)
        return "There's no new resolution to keep.";
    kconf_t next = cf;
    snprintf(next.mode, sizeof next.mode, "%s", trial_name);
    const char *err = save_conf(&next);
    if (err)
        return err;
    cf = next;
    end_trial(1);
    return NULL;
}

static const char *op_wifi(void *ctx, const char *ssid, const char *psk)
{
    (void)ctx;
    if (wifi.missing)
        return "Wi-Fi settings need NetworkManager (nmcli).";
    if (!strncmp(wifi.busy, "Joining", 7))
        return "It's already joining a network.";
    wifi_join(&wifi, ssid, psk);
    return NULL;
}

static void op_scan(void *ctx) { (void)ctx; wifi_scan(&wifi); }

static void op_show_code(void *ctx, const char *code)
{
    (void)ctx;
    snprintf(code_shown, sizeof code_shown, "%s", code);
}

static uint32_t op_random(void *ctx) { (void)ctx; return random32(); }
static uint32_t op_now(void *ctx) { (void)ctx; return now_ms(); }

static int listen_on(int port)
{
    int fd = socket(AF_INET6, SOCK_STREAM | SOCK_CLOEXEC, 0), one = 1, zero = 0;
    struct sockaddr_in6 a6 = {0};
    a6.sin6_family = AF_INET6;
    a6.sin6_port = htons((uint16_t)port);
    a6.sin6_addr = in6addr_any;
    if (fd >= 0) {
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &zero, sizeof zero);
        if (bind(fd, (struct sockaddr *)&a6, sizeof a6) == 0
                && listen(fd, 8) == 0)
            goto ok;
        close(fd);
    }
    struct sockaddr_in a4 = {0};
    a4.sin_family = AF_INET;
    a4.sin_port = htons((uint16_t)port);
    fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return -1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    if (bind(fd, (struct sockaddr *)&a4, sizeof a4) < 0 || listen(fd, 8) < 0) {
        fprintf(stderr, "kiosk3270: setup page on port %d: %s\n", port,
                strerror(errno));
        close(fd);
        return -1;
    }
ok:
    fcntl(fd, F_SETFL, O_NONBLOCK);
    fprintf(stderr, "kiosk3270: setup page on port %d\n", port);
    return fd;
}

static void accept_client(void)
{
    int fd = accept(listen_fd, NULL, NULL);
    if (fd < 0)
        return;
    int slot = setup_accept(&setup);
    if (slot < 0) {
        close(fd);
        return;
    }
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    struct timeval tv = {2, 0};
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    client[slot] = fd;
    client_since[slot] = now_ms();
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
    if (argc > 1)
        conf_path = argv[1];
    load_conf();
    urandom = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    srand((unsigned)time(NULL) ^ (unsigned)getpid());

    if (disp_open(&disp, cf.mode) < 0 || new_canvas() < 0)
        return 1;
    /* stop the text console drawing over us (and its cursor) */
    tty = open("/dev/tty1", O_RDWR | O_CLOEXEC);
    if (tty >= 0)
        ioctl(tty, KDSETMODE, KD_GRAPHICS);
    atexit(restore_console);
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGPIPE, SIG_IGN);

    static const setup_ops_t ops = {
        NULL, op_send, op_close, op_state, op_save, op_try_mode,
        op_keep_mode, op_wifi, op_scan, op_show_code, op_random, op_now,
    };
    setup_init(&setup, &ops, &cf);
    for (int i = 0; i < SETUP_CONNS; i++)
        client[i] = -1;
    if (cf.setup_port > 0)
        listen_fd = listen_on(cf.setup_port);
    wifi_init(&wifi, "wlan0", random32());
    drift(now_ms());
    wifi_list(&wifi);
    uint32_t started = now_ms(), last_list = started, last_msg = started;
    int hotspot_tried = 0;

    reconnect();
    unsigned shown = ~0u, shown_overlay = ~0u;
    while (!stopping) {
        uint32_t now = now_ms();
        /* the host */
        if (cstate == C_IDLE && after(next_try, now))
            start_connect();
        if (cstate == C_CONNECTING && after(connect_deadline, now))
            connected(0);
        /* the kiosk's own network, when there's none at boot */
        if (!hotspot_tried && !wifi.missing && !wifi.hotspot
                && after(started + HOTSPOT_AFTER_MS, now)) {
            char addr[64];
            hotspot_tried = 1;
            if (!address(addr, sizeof addr)) {
                fprintf(stderr, "kiosk3270: no network: starting %s\n",
                        wifi.hs_ssid);
                wifi_start_hotspot(&wifi);
            }
        }
        if (after(last_list + 30000, now) && wifi_idle(&wifi)) {
            last_list = now;
            wifi_list(&wifi);
        }
        setup.open = wifi.hotspot;
        setup_poll(&setup);
        if (trial && after(trial_until, now))
            end_trial(0);
        /* our own screens show the address, which can change */
        if (cstate != C_UP && (after(last_msg + 3000, now)
                               || wifi.version != wifi_seen)) {
            last_msg = now;
            if (after(drift_at + DRIFT_MS, now))
                drift(now);
            draw_message();
        }
        wifi_seen = wifi.version;
        for (int i = 0; i < SETUP_CONNS; i++)
            if (client[i] >= 0 && after(client_since[i] + CLIENT_MS, now)) {
                op_close(NULL, i);
                setup_closed(&setup, i);
            }
        update_overlay();

        if (tn.version != shown || overlay_version != shown_overlay) {
            shown = tn.version;
            shown_overlay = overlay_version;
            rd.overlay_move = cstate != C_UP;
            rd.overlay_fx = 1000 - drift_x;
            rd.overlay_fy = 1000 - drift_y;
            render_screen(&rd, &draw, &tn, 0);
            if (rd.dirty_y1 > rd.dirty_y0)
                disp_show(&disp, &draw, rd.dirty_y0, rd.dirty_y1);
        }

        struct pollfd p[3 + SETUP_CONNS];
        int np = 0, at_sock = -1, at_listen = -1, at_wifi = -1;
        int at_client[SETUP_CONNS];
        if (sock >= 0) {
            at_sock = np;
            p[np++] = (struct pollfd){sock, cstate == C_CONNECTING
                                            ? POLLOUT : POLLIN, 0};
        }
        if (listen_fd >= 0) {
            at_listen = np;
            p[np++] = (struct pollfd){listen_fd, POLLIN, 0};
        }
        if (wifi_fd(&wifi) >= 0) {
            at_wifi = np;
            p[np++] = (struct pollfd){wifi_fd(&wifi), POLLIN, 0};
        }
        for (int i = 0; i < SETUP_CONNS; i++) {
            at_client[i] = -1;
            if (client[i] >= 0) {
                at_client[i] = np;
                p[np++] = (struct pollfd){client[i], POLLIN, 0};
            }
        }
        if (poll(p, (nfds_t)np, 200) <= 0) {
            wifi_poll(&wifi);
            continue;
        }
        if (at_sock >= 0 && p[at_sock].revents) {
            if (cstate == C_CONNECTING) {
                int err = 0;
                socklen_t len = sizeof err;
                getsockopt(sock, SOL_SOCKET, SO_ERROR, &err, &len);
                connected(err == 0);
            } else {
                uint8_t buf[16384];
                ssize_t k = recv(sock, buf, sizeof buf, 0);
                if (k > 0) {
                    tn_input(&tn, buf, (size_t)k);
                } else if (k == 0 || (errno != EAGAIN && errno != EINTR)) {
                    char w[200];
                    where(w, sizeof w);
                    hang_up();
                    fprintf(stderr, "kiosk3270: connection closed\n");
                    message("The host closed the connection", w);
                    next_try = now_ms() + 3000;
                }
            }
        }
        if (at_listen >= 0 && (p[at_listen].revents & POLLIN))
            accept_client();
        if (at_wifi >= 0 && p[at_wifi].revents)
            wifi_poll(&wifi);
        for (int i = 0; i < SETUP_CONNS; i++) {
            if (at_client[i] < 0 || !p[at_client[i]].revents
                    || client[i] < 0)
                continue;
            uint8_t buf[2048];
            ssize_t k = recv(client[i], buf, sizeof buf, 0);
            if (k > 0) {
                setup_input(&setup, i, buf, (size_t)k);
            } else if (k == 0 || (errno != EAGAIN && errno != EINTR)) {
                op_close(NULL, i);
                setup_closed(&setup, i);
            }
        }
    }
    hang_up();
    disp_close(&disp);
    return 0;
}
