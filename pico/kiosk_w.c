/* SPDX-License-Identifier: GPL-3.0-or-later */
/* kiosk3270 on a Pico W (RP2040): join Wi-Fi, connect to the TN3270
 * host, log on, and show the screen as DVI text through PicoDVI.
 * Core 1 makes the picture; core 0 runs this loop, polling the Wi-Fi
 * chip and lwIP (no OS, no threads).  Settings come from
 * kiosk_config.h for now.  What it's doing also goes to USB serial. */
#include <stdio.h>
#include <string.h>

#include "pico/cyw43_arch.h"
#include "pico/stdlib.h"

#include "lwip/dns.h"
#include "lwip/ip_addr.h"
#include "lwip/tcp.h"

#include "dvi_w.h"
#include "kiosk_config.h"
#include "screen_tn.h"
#include "textmode.h"
#include "tn3270.h"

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

static char status[3][96];
static int nstatus;
static unsigned status_seed;
static uint32_t status_at;

static uint32_t now_ms(void)
{
    return to_ms_since_boot(get_absolute_time());
}

static void go(int s)
{
    state = s;
    since = now_ms();
}

/* a message on the screen (and USB serial) instead of the host's */
static void say(const char *what, const char *more)
{
    snprintf(status[0], sizeof status[0], "kiosk3270");
    snprintf(status[1], sizeof status[1], "%s", what);
    snprintf(status[2], sizeof status[2], "%s", more ? more : "");
    nstatus = more ? 3 : 2;
    const char *lines[3] = {status[0], status[1], status[2]};
    screen_status(lines, nstatus, ++status_seed);
    status_at = now_ms();
    shown_records = -1;
    printf("kiosk3270: %s%s%s\n", what, more ? " - " : "",
           more ? more : "");
}

static void retry(int s, const char *why)
{
    char more[64];
    snprintf(more, sizeof more, "trying again in %d s", RETRY_MS / 1000);
    say(why, more);
    after_wait = s;
    wait_until = now_ms() + RETRY_MS;
    go(S_WAIT);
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
    for (struct pbuf *q = pb; q; q = q->next)
        tn_input(&tn, q->payload, q->len);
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
    char why[48];
    snprintf(why, sizeof why, "Connection lost (lwIP error %d)", err);
    retry(S_DIAL, why);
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
    else if (e != ERR_INPROGRESS)
        retry(S_DIAL, "Can't look up " KIOSK_HOST);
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
    uint32_t t = now_ms();
    int link = cyw43_tcpip_link_status(&cyw43_state, CYW43_ITF_STA);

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
            char ip[48];
            snprintf(ip, sizeof ip, "on Wi-Fi as %s",
                     ip4addr_ntoa(netif_ip4_addr(
                         &cyw43_state.netif[CYW43_ITF_STA])));
            printf("kiosk3270: %s\n", ip);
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
            retry(S_DIAL, "No answer from " KIOSK_HOST);
        }
        break;
    case S_UP:
        flush_pending();
        if (tn.records && tn.version != shown_version) {
            screen_tn(&tn, glyphs);
            shown_version = tn.version;
            if (shown_records <= 0)
                printf("kiosk3270: showing the host's %dx%d screen\n",
                       tn.rows, tn.cols);
            shown_records = tn.records;
        }
        break;
    case S_WAIT:
        if ((int32_t)(t - wait_until) >= 0)
            go(after_wait);
        break;
    }
    /* a message box that stays up moves now and then */
    if (shown_records < 0 && t - status_at > MOVE_MS) {
        const char *lines[3] = {status[0], status[1], status[2]};
        screen_status(lines, nstatus, ++status_seed);
        status_at = t;
    }
}

int main(void)
{
    tm_font_init(64);
    tm_clear(0);
    dvi_w_start();
    stdio_init_all();

    say("Starting Wi-Fi", NULL);
    if (cyw43_arch_init_with_country(KIOSK_COUNTRY) != 0) {
        say("The Wi-Fi chip didn't start", "check it's a Pico W");
        for (;;)
            sleep_ms(1000);
    }
    cyw43_arch_enable_sta_mode();

    for (;;) {
        cyw43_arch_poll();
        step();
        cyw43_arch_wait_for_work_until(make_timeout_time_ms(10));
    }
}
