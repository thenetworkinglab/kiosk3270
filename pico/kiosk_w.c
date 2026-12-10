/* SPDX-License-Identifier: GPL-3.0-or-later */
/* kiosk3270 on a Pico W or Pico 2 W: join Wi-Fi, connect to the TN3270
 * host, log on, and show the screen as DVI text.  On the Pico W
 * (RP2040) core 1 makes the picture through PicoDVI; on the Pico 2 W
 * (RP2350) core 1 makes each scanline as the HSTX block sends it, at
 * 800x600.  Core 0 runs
 * this loop, polling the Wi-Fi chip and lwIP (no OS, no threads).  Settings come from
 * kiosk_config.h for now.  What it's doing also goes to USB serial,
 * with the time since power-on; the first boot's timeline is printed
 * again once the host's screen is up, and whenever a key is pressed
 * on the serial line. */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "pico/cyw43_arch.h"
#include "pico/stdlib.h"

#include "lwip/dhcp.h"
#include "lwip/dns.h"
#include "lwip/ip_addr.h"
#include "lwip/tcp.h"

#if PICO_RP2350
#include "hstx_dvi.h"
#else
#include "dvi_w.h"
#endif
#include "kiosk_config.h"
#include "screen_tn.h"
#include "textmode.h"
#include "tn3270.h"

/* kiosk_config.h files from before there was a static address */
#ifndef KIOSK_IP
#define KIOSK_IP ""
#define KIOSK_NETMASK ""
#define KIOSK_GATEWAY ""
#define KIOSK_DNS ""
#endif

#define JOIN_TIMEOUT_MS 30000
#define DIAL_TIMEOUT_MS 15000
#define RETRY_MS 5000
#define MOVE_MS 60000                   /* move a message box this often */

enum { S_JOIN, S_JOINING, S_DIAL, S_RESOLVING, S_CONNECTING, S_UP,
       S_WAIT };

static int state = S_JOIN;
static uint32_t since;                  /* when state began */
static uint32_t wait_until;
static int after_wait;                  /* the state S_WAIT leads to */

static tn_t tn;
static tn_glyph_t glyphs[TN_MAX_CELLS];
static unsigned shown_version;
static int shown_records;

static struct tcp_pcb *pcb;
static ip_addr_t host_ip;
static uint8_t pending[2048];           /* to the host, when lwIP is full */
static size_t npending;

static char status[4][96];
static int nstatus;
static unsigned status_seed;
static uint32_t status_at;

static uint32_t now_ms(void)
{
    return to_ms_since_boot(get_absolute_time());
}

/* the timeline: what happened when, from power-on, for the first boot
 * (the serial line usually isn't being read that early) */
#define MARKS 40
static struct { uint32_t ms; char what[72]; } marks[MARKS];
static int nmarks;

static void mark(const char *fmt, ...)
{
    char what[72];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(what, sizeof what, fmt, ap);
    va_end(ap);
    uint32_t t = now_ms();
    printf("[%3lu.%03lu] %s\n", (unsigned long)(t / 1000),
           (unsigned long)(t % 1000), what);
    if (nmarks < MARKS) {
        marks[nmarks].ms = t;
        snprintf(marks[nmarks].what, sizeof marks[nmarks].what, "%s", what);
        nmarks++;
    }
}

static void print_timeline(void)
{
    printf("\nkiosk3270: from power-on (seconds; +gap since the line "
           "before)\n");
    for (int i = 0; i < nmarks; i++) {
        uint32_t t = marks[i].ms, gap = i ? t - marks[i - 1].ms : t;
        printf("  %3lu.%03lu  +%2lu.%03lu  %s\n",
               (unsigned long)(t / 1000), (unsigned long)(t % 1000),
               (unsigned long)(gap / 1000), (unsigned long)(gap % 1000),
               marks[i].what);
    }
    if (nmarks == MARKS)
        printf("  (only the first %d events are kept)\n", MARKS);
    printf("\n");
}

static void go(int s)
{
    state = s;
    since = now_ms();
}

static void show_status(void)
{
    const char *lines[4] = {status[0], status[1], status[2], status[3]};
    screen_status(lines, nstatus, ++status_seed);
    status_at = now_ms();
}

/* a message on the screen (and USB serial) instead of the host's:
   what happened, an optional hint, and an optional last line */
static void say_hint(const char *what, const char *hint, const char *more)
{
    nstatus = 0;
    snprintf(status[nstatus++], sizeof status[0], "kiosk3270");
    snprintf(status[nstatus++], sizeof status[0], "%s", what);
    if (hint)
        snprintf(status[nstatus++], sizeof status[0], "%s", hint);
    if (more)
        snprintf(status[nstatus++], sizeof status[0], "%s", more);
    show_status();
    shown_records = -1;
    mark("%s%s%s%s%s", what, hint ? " - " : "", hint ? hint : "",
         more ? " - " : "", more ? more : "");
}

static void say(const char *what, const char *more)
{
    say_hint(what, NULL, more);
}

static void retry_hint(int s, const char *why, const char *hint)
{
    char more[64];
    snprintf(more, sizeof more, "trying again in %d s", RETRY_MS / 1000);
    say_hint(why, hint, more);
    after_wait = s;
    wait_until = now_ms() + RETRY_MS;
    go(S_WAIT);
}

static void retry(int s, const char *why)
{
    retry_hint(s, why, NULL);
}

static void flush_pending(void)
{
    if (!pcb || !npending)
        return;
    size_t n = npending;
    if (n > tcp_sndbuf(pcb))
        n = tcp_sndbuf(pcb);
    if (n && tcp_write(pcb, pending, (u16_t)n, TCP_WRITE_FLAG_COPY)
            == ERR_OK) {
        memmove(pending, pending + n, npending - n);
        npending -= n;
        tcp_output(pcb);
    }
}

/* tn3270's bytes for the host */
static void tn_send(void *ctx, const uint8_t *d, size_t n)
{
    (void)ctx;
    if (n > sizeof pending - npending) {
        printf("kiosk3270: %u bytes for the host lost (send buffer full)\n",
               (unsigned)n);
        return;
    }
    memcpy(pending + npending, d, n);
    npending += n;
    flush_pending();
}

/* shut the connection; returns what an lwIP callback should return */
static err_t hang_up(void)
{
    err_t r = ERR_OK;
    if (pcb) {
        tcp_arg(pcb, NULL);
        tcp_recv(pcb, NULL);
        tcp_err(pcb, NULL);
        tcp_sent(pcb, NULL);
        if (tcp_close(pcb) != ERR_OK) {
            tcp_abort(pcb);
            r = ERR_ABRT;
        }
        pcb = NULL;
    }
    npending = 0;
    return r;
}

static err_t on_recv(void *arg, struct tcp_pcb *p, struct pbuf *pb,
                     err_t err)
{
    (void)arg;
    (void)err;
    if (!pb) {
        err_t r = hang_up();
        retry(S_DIAL, "The host closed the connection");
        return r;
    }
    int records = tn.records, logon = tn.logon_done, in3270 = tn.in3270;
    for (struct pbuf *q = pb; q; q = q->next)
        tn_input(&tn, q->payload, q->len);
    if (!in3270 && tn.in3270)
        mark("Telnet: in 3270 mode");
    if (tn.records != records && tn.records <= 6)
        mark("record %d from the host (%u bytes in this packet)",
             tn.records, (unsigned)pb->tot_len);
    if (!logon && tn.logon_done)
        mark("logon typed and sent");
    tcp_recved(p, pb->tot_len);
    pbuf_free(pb);
    return ERR_OK;
}

static err_t on_sent(void *arg, struct tcp_pcb *p, u16_t len)
{
    (void)arg;
    (void)p;
    (void)len;
    flush_pending();
    return ERR_OK;
}

static void on_err(void *arg, err_t err)
{
    (void)arg;
    pcb = NULL;                         /* lwIP has freed it */
    npending = 0;
    char why[96], where[64];
    snprintf(where, sizeof where, "%s:%d", KIOSK_HOST, KIOSK_PORT);
    bool connecting = state == S_CONNECTING;
    if (err == ERR_RST && connecting) {
        /* the machine is there, but nothing answers on that port */
        snprintf(why, sizeof why, "Nothing is listening on %s", where);
        retry_hint(S_DIAL, why, "Is snahost running? Is the port right?");
    } else if (err == ERR_RST) {
        retry_hint(S_DIAL, "The host dropped the connection",
                   "snahost may have stopped or restarted");
    } else if (err == ERR_ABRT && connecting) {
        snprintf(why, sizeof why, "No answer from %s", where);
        retry_hint(S_DIAL, why, "Is the address right, and the machine on?");
    } else if (err == ERR_ABRT) {
        retry_hint(S_DIAL, "Lost touch with the host",
                   "It stopped answering: off, asleep, or off the network");
    } else if (err == ERR_CLSD) {
        retry(S_DIAL, "The host closed the connection");
    } else {
        snprintf(why, sizeof why, "Connection lost (lwIP error %d)", err);
        retry(S_DIAL, why);
    }
}

static err_t on_connected(void *arg, struct tcp_pcb *p, err_t err)
{
    (void)arg;
    if (err != ERR_OK) {
        retry(S_DIAL, "Couldn't connect");
        return err;
    }
    tn_init(&tn, "IBM-DYNAMIC", TM_ROWS, TM_COLS, tn_send, NULL);
    tn_set_logon(&tn, KIOSK_LOGON);
    shown_version = tn.version - 1;
    shown_records = 0;
    p->so_options |= SOF_KEEPALIVE;     /* notice a host that's gone */
    p->keep_idle = 20000;
    p->keep_intvl = 5000;
    p->keep_cnt = 4;
    char where[64];
    snprintf(where, sizeof where, "%s:%d", KIOSK_HOST, KIOSK_PORT);
    say("Connected; waiting for the host", where);
    go(S_UP);
    return ERR_OK;
}

static void dial(void)
{
    char where[64];
    snprintf(where, sizeof where, "%s:%d", KIOSK_HOST, KIOSK_PORT);
    pcb = tcp_new_ip_type(IPADDR_TYPE_V4);
    if (!pcb) {
        retry(S_DIAL, "Out of memory for a connection");
        return;
    }
    tcp_arg(pcb, NULL);
    tcp_recv(pcb, on_recv);
    tcp_err(pcb, on_err);
    tcp_sent(pcb, on_sent);
    tcp_nagle_disable(pcb);
    say("Connecting to", where);
    if (tcp_connect(pcb, &host_ip, KIOSK_PORT, on_connected) != ERR_OK) {
        hang_up();
        retry(S_DIAL, "Couldn't connect");
        return;
    }
    go(S_CONNECTING);
}

static void on_dns(const char *name, const ip_addr_t *ip, void *arg)
{
    (void)name;
    (void)arg;
    if (state != S_RESOLVING)
        return;
    if (!ip) {
        retry(S_DIAL, "Can't find the host's address: " KIOSK_HOST);
        return;
    }
    host_ip = *ip;
    dial();
}

static void resolve(void)
{
    if (ipaddr_aton(KIOSK_HOST, &host_ip)) {
        dial();
        return;
    }
    go(S_RESOLVING);
    err_t e = dns_gethostbyname(KIOSK_HOST, &host_ip, on_dns, NULL);
    if (e == ERR_OK)
        dial();
    else if (e == ERR_INPROGRESS)
        mark("looking up %s", KIOSK_HOST);
    else
        retry(S_DIAL, "Can't look up " KIOSK_HOST);
}

/* After the Wi-Fi interface is (re)made: a fixed address instead of
 * DHCP, if kiosk_config.h gives one.  The interface counts as up as
 * soon as it has joined, so there's nothing to wait for. */
static void static_address(void)
{
    ip4_addr_t ip, mask, gw, dns;
    if (!KIOSK_IP[0])
        return;
    if (!ip4addr_aton(KIOSK_IP, &ip) || !ip4addr_aton(KIOSK_NETMASK, &mask)
            || !ip4addr_aton(KIOSK_GATEWAY, &gw)) {
        mark("KIOSK_IP, KIOSK_NETMASK or KIOSK_GATEWAY isn't an address; "
             "using DHCP");
        return;
    }
    struct netif *n = &cyw43_state.netif[CYW43_ITF_STA];
    dhcp_stop(n);
    netif_set_addr(n, &ip, &mask, &gw);
    if (ip4addr_aton(KIOSK_DNS, &dns)) {
        ip_addr_t d;
        ip_addr_copy_from_ip4(d, dns);
        dns_setserver(0, &d);
    }
    mark("fixed address %s, no DHCP", KIOSK_IP);
}

static void join(void)
{
    uint32_t auth = KIOSK_WIFI_PASSWORD[0] ? CYW43_AUTH_WPA2_MIXED_PSK
                                           : CYW43_AUTH_OPEN;
    say("Joining Wi-Fi", "\"" KIOSK_WIFI_SSID "\"");
    if (cyw43_arch_wifi_connect_async(KIOSK_WIFI_SSID, KIOSK_WIFI_PASSWORD,
                                      auth) != 0) {
        retry(S_JOIN, "Wi-Fi wouldn't start joining");
        return;
    }
    go(S_JOINING);
}

static void step(void)
{
    static int last_link = 99, timeline_shown;
    static const char *const link_names[] = {
        "bad password", "no such network", "failed", "down",
        "joined", "joined, no IP address yet", "up",
    };
    uint32_t t = now_ms();
    int link = cyw43_tcpip_link_status(&cyw43_state, CYW43_ITF_STA);
    if (link != last_link && link >= -3 && link <= 3) {
        mark("Wi-Fi link: %s", link_names[link + 3]);
        last_link = link;
    }

    if (state >= S_DIAL && state != S_WAIT && link != CYW43_LINK_UP) {
        hang_up();
        retry(S_JOIN, "Lost the Wi-Fi");
        return;
    }
    switch (state) {
    case S_JOIN:
        join();
        break;
    case S_JOINING:
        if (link == CYW43_LINK_UP) {
            mark("on Wi-Fi as %s", ip4addr_ntoa(netif_ip4_addr(
                     &cyw43_state.netif[CYW43_ITF_STA])));
            go(S_DIAL);
        } else if (link == CYW43_LINK_BADAUTH) {
            retry(S_JOIN, "Wi-Fi: wrong password");
        } else if (link == CYW43_LINK_NONET) {
            retry(S_JOIN, "Wi-Fi: can't see \"" KIOSK_WIFI_SSID "\"");
        } else if (link == CYW43_LINK_FAIL) {
            retry(S_JOIN, "Wi-Fi: couldn't join");
        } else if (t - since > JOIN_TIMEOUT_MS) {
            cyw43_arch_disable_sta_mode();
            cyw43_arch_enable_sta_mode();
            static_address();
            retry(S_JOIN, "Wi-Fi: no answer");
        }
        break;
    case S_DIAL:
        resolve();
        break;
    case S_RESOLVING:
    case S_CONNECTING:
        if (t - since > DIAL_TIMEOUT_MS) {
            hang_up();
            retry_hint(S_DIAL, "No answer from " KIOSK_HOST,
                       "Is the address right, and the machine on?");
        }
        break;
    case S_UP:
        flush_pending();
        if (tn.records && tn.version != shown_version) {
            screen_tn(&tn, glyphs);
            shown_version = tn.version;
            if (shown_records <= 0)
                mark("showing the host's %dx%d screen (record %d)",
                     tn.rows, tn.cols, tn.records);
            shown_records = tn.records;
            if (!timeline_shown) {
                timeline_shown = 1;
                print_timeline();
            }
        }
        break;
    case S_WAIT:
        if ((int32_t)(t - wait_until) >= 0)
            go(after_wait);
        break;
    }
    /* a message box that stays up moves now and then */
    if (shown_records < 0 && t - status_at > MOVE_MS) {
        show_status();
    }
}

int main(void)
{
    mark("main");
    tm_font_init(64);
    mark("font made");
    tm_clear(0);
#if PICO_RP2350
    dvi_start(tm_line);
#else
    dvi_w_start();
#endif
    stdio_init_all();
    mark("DVI started");

    say("Starting Wi-Fi", NULL);
    if (cyw43_arch_init_with_country(KIOSK_COUNTRY) != 0) {
        say("The Wi-Fi chip didn't start", "check it's a Pico W");
        for (;;)
            sleep_ms(1000);
    }
    cyw43_arch_enable_sta_mode();
    static_address();
    mark("Wi-Fi chip ready");

    for (;;) {
        cyw43_arch_poll();
        step();
#if PICO_RP2350
        if (dvi_check())
            mark("picture restarted (%lu so far)",
                 (unsigned long)dvi_restarts());
#endif
        if (getchar_timeout_us(0) != PICO_ERROR_TIMEOUT)
            print_timeline();           /* any key on the serial line */
        cyw43_arch_wait_for_work_until(make_timeout_time_ms(10));
    }
}
