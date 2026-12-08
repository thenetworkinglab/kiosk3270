/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copy this to kiosk_config.h (which git ignores) and fill it in; the
 * Pico W firmware is built with it until there's a setup page. */
#ifndef KIOSK_CONFIG_H
#define KIOSK_CONFIG_H

/* the Wi-Fi network (2.4 GHz); "" for an open one */
#define KIOSK_WIFI_SSID "your network"
#define KIOSK_WIFI_PASSWORD "your password"

/* where snahost (or any TN3270 server) listens: an IP address, or a
 * name your DNS knows (not a .local one) */
#define KIOSK_HOST "192.0.2.1"
#define KIOSK_PORT 2323

/* a fixed address for the kiosk, which skips DHCP and saves a few
 * seconds at power-on; "" to get one by DHCP.  Pick one your router
 * won't give to anything else (outside its DHCP range, or reserved). */
#define KIOSK_IP ""
#define KIOSK_NETMASK "255.255.255.0"
#define KIOSK_GATEWAY "192.0.2.254"
#define KIOSK_DNS "192.0.2.254"

/* typed into the first screen and sent with ENTER; "" for none */
#define KIOSK_LOGON "LOGON APPLID(NEWS)"

/* the Wi-Fi country, e.g. CYW43_COUNTRY('C', 'A', 0); this one is safe
 * anywhere but may not see every channel */
#define KIOSK_COUNTRY CYW43_COUNTRY_WORLDWIDE

#endif
