/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "linux_wifi.h"

enum { J_NONE, J_LIST, J_SCAN, J_JOIN, J_HOTSPOT, J_NOAUTO, J_FORGET };

void wifi_init(wifi_t *w, const char *ifname, unsigned random)
{
    memset(w, 0, sizeof *w);
    w->fd = -1;
    w->pid = -1;
    snprintf(w->ifname, sizeof w->ifname, "%s", ifname);
    /* kiosk3270-XXXX from the end of the MAC address */
    char path[64], mac[32] = "";
    snprintf(path, sizeof path, "/sys/class/net/%s/address", ifname);
    FILE *f = fopen(path, "r");
    if (f) {
        if (!fgets(mac, sizeof mac, f))
            mac[0] = 0;
        fclose(f);
    }
    unsigned a = 0, b = 0;
    size_t n = strlen(mac);
    if (n >= 17)
        sscanf(mac + 12, "%x:%x", &a, &b);
    else
        a = random & 0xFF, b = (random >> 8) & 0xFF;
    snprintf(w->hs_ssid, sizeof w->hs_ssid, "kiosk3270-%02x%02x", a, b);
    /* letters and digits that can't be mistaken for each other */
    static const char set[] = "abcdefghjkmnpqrstuvwxyz23456789";
    unsigned char rb[8] = {0};
    int rf = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (rf < 0 || read(rf, rb, sizeof rb) != (ssize_t)sizeof rb)
        for (int i = 0; i < 8; i++)
            rb[i] = (unsigned char)(random >> (i * 4));
    if (rf >= 0)
        close(rf);
    for (int i = 0; i < 8; i++)
        w->hs_psk[i] = set[rb[i] % (sizeof set - 1)];
    w->hs_psk[8] = 0;
}

int wifi_fd(const wifi_t *w) { return w->fd; }
int wifi_idle(const wifi_t *w) { return w->pid < 0 && !w->nq; }

static void queue(wifi_t *w, int job)
{
    if (w->missing)
        return;
    for (int i = 0; i < w->nq; i++)
        if (w->queue[i] == job)
            return;
    if (w->nq < 8)
        w->queue[w->nq++] = job;
}

static void set_busy(wifi_t *w, const char *text)
{
    if (strcmp(w->busy, text)) {
        snprintf(w->busy, sizeof w->busy, "%s", text);
        w->version++;
    }
}

static void start(wifi_t *w, int job)
{
    const char *argv[24];
    int n = 0;
    argv[n++] = "nmcli";
    switch (job) {
    case J_LIST:
    case J_SCAN:
        argv[n++] = "-t";
        argv[n++] = "-f";
        argv[n++] = "ACTIVE,SSID,SIGNAL,SECURITY";
        argv[n++] = "device";
        argv[n++] = "wifi";
        argv[n++] = "list";
        argv[n++] = "ifname";
        argv[n++] = w->ifname;
        argv[n++] = "--rescan";
        argv[n++] = job == J_SCAN ? "yes" : "no";
        if (job == J_SCAN)
            set_busy(w, "Looking for networks...");
        break;
    case J_JOIN:
        argv[n++] = "--wait";
        argv[n++] = "45";
        argv[n++] = "device";
        argv[n++] = "wifi";
        argv[n++] = "connect";
        argv[n++] = w->join_ssid;
        if (w->join_psk[0]) {
            argv[n++] = "password";
            argv[n++] = w->join_psk;
        }
        argv[n++] = "ifname";
        argv[n++] = w->ifname;
        {
            char b[80];
            snprintf(b, sizeof b, "Joining %s...", w->join_ssid);
            set_busy(w, b);
        }
        break;
    case J_HOTSPOT:
        argv[n++] = "device";
        argv[n++] = "wifi";
        argv[n++] = "hotspot";
        argv[n++] = "ifname";
        argv[n++] = w->ifname;
        argv[n++] = "con-name";
        argv[n++] = WIFI_SETUP_CON;
        argv[n++] = "ssid";
        argv[n++] = w->hs_ssid;
        argv[n++] = "band";
        argv[n++] = "bg";
        argv[n++] = "password";
        argv[n++] = w->hs_psk;
        set_busy(w, "Starting the setup network...");
        break;
    case J_NOAUTO:              /* never come up as the hotspot at boot */
        argv[n++] = "connection";
        argv[n++] = "modify";
        argv[n++] = WIFI_SETUP_CON;
        argv[n++] = "connection.autoconnect";
        argv[n++] = "no";
        break;
    case J_FORGET:
        argv[n++] = "connection";
        argv[n++] = "delete";
        argv[n++] = WIFI_SETUP_CON;
        break;
    }
    argv[n] = NULL;
    int p[2];
    if (pipe(p) < 0)
        return;
    pid_t pid = fork();
    if (pid < 0) {
        close(p[0]);
        close(p[1]);
        return;
    }
    if (pid == 0) {
        dup2(p[1], 1);
        dup2(p[1], 2);
        close(p[0]);
        close(p[1]);
        setenv("LC_ALL", "C", 1);
        execvp("nmcli", (char *const *)argv);
        _exit(127);
    }
    close(p[1]);
    fcntl(p[0], F_SETFL, O_NONBLOCK);
    fcntl(p[0], F_SETFD, FD_CLOEXEC);
    w->pid = pid;
    w->fd = p[0];
    w->job = job;
    w->outlen = 0;
}

/* nmcli -t fields: ':' between them, "\:" and "\\" inside */
static int split(char *line, char **field, int max)
{
    int n = 0;
    char *o = line;
    field[n++] = o;
    for (char *p = line; *p; p++) {
        if (*p == '\\' && p[1]) {
            *o++ = *++p;
        } else if (*p == ':' && n < max) {
            *o++ = 0;
            field[n++] = o;
        } else {
            *o++ = *p;
        }
    }
    *o = 0;
    return n;
}

static int by_signal(const void *a, const void *b)
{
    return ((const wifi_net_t *)b)->signal - ((const wifi_net_t *)a)->signal;
}

static void parse_list(wifi_t *w)
{
    wifi_net_t nets[WIFI_NETS];
    int nn = 0;
    char cur[33] = "";
    for (char *line = w->out, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next)
            *next++ = 0;
        char *f[4];
        if (split(line, f, 4) < 4 || !f[1][0])
            continue;               /* hidden networks have no name */
        if (!strcmp(f[0], "yes"))
            snprintf(cur, sizeof cur, "%s", f[1]);
        int dup = -1;
        for (int i = 0; i < nn; i++)
            if (!strcmp(nets[i].ssid, f[1]))
                dup = i;
        int sig = atoi(f[2]);
        if (dup >= 0) {
            if (sig > nets[dup].signal)
                nets[dup].signal = sig;
            continue;
        }
        if (nn == WIFI_NETS)
            continue;
        snprintf(nets[nn].ssid, sizeof nets[nn].ssid, "%s", f[1]);
        nets[nn].signal = sig;
        nets[nn].secure = f[3][0] && strcmp(f[3], "--");
        nn++;
    }
    qsort(nets, (size_t)nn, sizeof *nets, by_signal);
    memcpy(w->nets, nets, sizeof nets);
    w->nnets = nn;
    if (!w->hotspot)
        snprintf(w->ssid, sizeof w->ssid, "%s", cur);
    w->version++;
}

/* the last line nmcli printed, without "Error: " */
static const char *last_line(wifi_t *w)
{
    char *s = w->out;
    while (w->outlen && (s[w->outlen - 1] == '\n' || s[w->outlen - 1] == ' '))
        s[--w->outlen] = 0;
    char *l = strrchr(s, '\n');
    l = l ? l + 1 : s;
    if (!strncmp(l, "Error: ", 7))
        l += 7;
    return l;
}

static void finish(wifi_t *w, int status)
{
    int ok = WIFSIGNALED(status) ? 0 : WEXITSTATUS(status) == 0;
    if (!WIFSIGNALED(status) && WEXITSTATUS(status) == 127) {
        w->missing = 1;             /* no NetworkManager */
        w->nq = 0;
        snprintf(w->message, sizeof w->message, "Wi-Fi settings need "
                 "NetworkManager (nmcli), which isn't here.");
        w->message_ok = 0;
    }
    switch (w->job) {
    case J_LIST:
    case J_SCAN:
        if (ok)
            parse_list(w);
        break;
    case J_JOIN:
        if (ok) {
            snprintf(w->message, sizeof w->message, "Joined %s.",
                     w->join_ssid);
            w->hotspot = 0;
            snprintf(w->ssid, sizeof w->ssid, "%s", w->join_ssid);
            queue(w, J_FORGET);
        } else {
            snprintf(w->message, sizeof w->message, "Couldn't join %s: %s",
                     w->join_ssid, last_line(w));
            if (w->join_from_hotspot) {
                w->hotspot = 0;
                queue(w, J_HOTSPOT);
            }
        }
        w->message_ok = ok;
        memset(w->join_psk, 0, sizeof w->join_psk);
        queue(w, J_LIST);
        break;
    case J_HOTSPOT:
        if (ok) {
            w->hotspot = 1;
            w->ssid[0] = 0;
            queue(w, J_NOAUTO);
        } else {
            snprintf(w->message, sizeof w->message, "Couldn't start the "
                     "setup network: %s", last_line(w));
            w->message_ok = 0;
        }
        break;
    }
    if (!ok)
        fprintf(stderr, "kiosk3270: nmcli (%d) failed: %s\n", w->job,
                last_line(w));
    w->job = J_NONE;
    w->version++;
}

void wifi_poll(wifi_t *w)
{
    if (w->fd >= 0) {
        for (;;) {
            int room = (int)sizeof w->out - 1 - w->outlen;
            char junk[512];
            ssize_t k = room > 0 ? read(w->fd, w->out + w->outlen, (size_t)room)
                                 : read(w->fd, junk, sizeof junk);
            if (k > 0) {
                if (room > 0)
                    w->outlen += (int)k;
                w->out[w->outlen] = 0;
                continue;
            }
            if (k < 0 && (errno == EAGAIN || errno == EINTR))
                return;                     /* more to come */
            break;                          /* the end */
        }
        close(w->fd);
        w->fd = -1;
        int status = 0;
        waitpid(w->pid, &status, 0);
        w->pid = -1;
        finish(w, status);
    }
    if (w->pid < 0 && w->nq) {
        int job = w->queue[0];
        memmove(w->queue, w->queue + 1, sizeof(int) * (size_t)--w->nq);
        start(w, job);
    }
    if (w->pid < 0 && !w->nq)
        set_busy(w, "");
}

void wifi_list(wifi_t *w) { queue(w, J_LIST); wifi_poll(w); }
void wifi_scan(wifi_t *w) { queue(w, J_SCAN); wifi_poll(w); }

void wifi_join(wifi_t *w, const char *ssid, const char *psk)
{
    snprintf(w->join_ssid, sizeof w->join_ssid, "%s", ssid);
    snprintf(w->join_psk, sizeof w->join_psk, "%s", psk);
    w->join_from_hotspot = w->hotspot;
    w->message[0] = 0;
    queue(w, J_JOIN);
    wifi_poll(w);
}

void wifi_start_hotspot(wifi_t *w)
{
    queue(w, J_SCAN);               /* a list for the page first */
    queue(w, J_HOTSPOT);
    wifi_poll(w);
}
