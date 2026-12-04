# SPDX-License-Identifier: GPL-3.0-or-later
#   make                 kiosk3270-dump (any computer: try it, save a screenshot)
#   make kiosk3270       the framebuffer client (Linux, e.g. Raspberry Pi OS)
#   sudo make install    install it, its service and a settings file (Linux)
#   make setupdemo       the setup page with a pretend kiosk (any computer)
#   make test            the tests
#   make data            regenerate src/font_data.c, src/charset.c and
#                        src/setup_page.c (from src/setup.html)
CC ?= cc
CFLAGS ?= -O2 -Wall -Wextra -std=c11 -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE
CORE = src/tn3270.c src/render.c src/font.c src/font_data.c src/charset.c
SETUP = src/conf.c src/setup.c src/setup_page.c
LINUX = src/main_linux.c src/linux_display.c src/linux_wifi.c
HDRS = $(wildcard src/*.h)
PREFIX ?= /usr/local
CONF ?= /boot/firmware/kiosk3270.conf

all: kiosk3270-dump

kiosk3270-dump: $(CORE) src/main_dump.c $(HDRS)
	$(CC) $(CFLAGS) -o $@ $(CORE) src/main_dump.c -lm

kiosk3270: $(CORE) $(SETUP) $(LINUX) $(HDRS)
	$(CC) $(CFLAGS) -o $@ $(CORE) $(SETUP) $(LINUX) -lm

setupdemo: kiosk3270-setupdemo
kiosk3270-setupdemo: $(SETUP) src/main_setupdemo.c $(HDRS)
	$(CC) $(CFLAGS) -o $@ $(SETUP) src/main_setupdemo.c

tests/test_setup: tests/test_setup.c $(SETUP) $(HDRS)
	$(CC) $(CFLAGS) -Isrc -o $@ tests/test_setup.c $(SETUP)

test: tests/test_setup
	tests/test_setup

install: kiosk3270
	install -m 755 kiosk3270 $(PREFIX)/bin/kiosk3270
	install -m 644 pi/kiosk3270.service /etc/systemd/system/kiosk3270.service
	[ -e $(CONF) ] || install -m 644 pi/kiosk3270.conf $(CONF)
	systemctl daemon-reload

data:
	python3 tools/mkdata.py
	python3 tools/mkpage.py

clean:
	rm -f kiosk3270 kiosk3270-dump kiosk3270-setupdemo tests/test_setup

.PHONY: all install data clean setupdemo test
