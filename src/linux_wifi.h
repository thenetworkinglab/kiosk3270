/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Wi-Fi through NetworkManager (nmcli), one command at a time in the
 * background: poll wifi_fd() for reading and call wifi_poll(). */
#ifndef KIOSK_LINUX_WIFI_H
#define KIOSK_LINUX_WIFI_H

#include <sys/types.h>

#define WIFI_NETS 24
#define WIFI_SETUP_CON "kiosk3270-setup"    /* the hotspot's profile */

typedef struct {
    char ssid[33];
    int signal, secure;
} wifi_net_t;

typedef struct {
    char ifname[16];
    /* the command running */
    pid_t pid;
    int fd, job;
    char out[8192];
    int outlen;
    int queue[8], nq;
    char join_ssid[33], join_psk[64];
    /* what is known */
    int missing;                    /* no nmcli */
    char ssid[33];                  /* the network it is on; "" none */
    int hotspot;                    /* its own network is up */
    int join_from_hotspot;
    char hs_ssid[33], hs_psk[12];   /* the hotspot's name and password */
    wifi_net_t nets[WIFI_NETS];
    int nnets;
    char busy[80];                  /* what it is doing, "" = nothing */
    char message[160];              /* how the last join went */
    int message_ok;
    unsigned version;               /* changes with any of the above */
} wifi_t;

/* hs_ssid / hs_psk are made up here from the MAC address and random. */
void wifi_init(wifi_t *w, const char *ifname, unsigned random);
int wifi_fd(const wifi_t *w);
void wifi_poll(wifi_t *w);
int wifi_idle(const wifi_t *w);
void wifi_list(wifi_t *w);              /* what it already knows */
void wifi_scan(wifi_t *w);              /* look again */
void wifi_join(wifi_t *w, const char *ssid, const char *psk);
void wifi_start_hotspot(wifi_t *w);

#endif
