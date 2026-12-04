/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The settings: read from "key = value" text, and written back into the
 * same text so comments and order survive.  No OS, no malloc. */
#ifndef KIOSK_CONF_H
#define KIOSK_CONF_H

typedef struct {
    char host[128], port[8], logon[96], terminal[32];
    int columns, rows;              /* 0 = fit the display */
    int retry;                      /* seconds between connection tries */
    char mode[24];                  /* "" = the monitor's choice, else
                                       "1280x720@60" or "1280x720" */
    int setup_port;                 /* the setup page; 0 = none */
} kconf_t;

void conf_defaults(kconf_t *c);
/* Defaults, then whatever the text sets. */
void conf_parse(kconf_t *c, const char *text);
/* old with c's values put in: a key's line is replaced where it is (or a
 * commented-out "#key =" line, if the key has none), unset keys
 * (columns 0, mode "") are commented out, and missing keys go at the end.
 * Returns the length written to out, or -1 if size is too small. */
int conf_write(const kconf_t *c, const char *old, char *out, int size);

#endif
