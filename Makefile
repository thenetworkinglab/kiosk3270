# SPDX-License-Identifier: GPL-3.0-or-later
#   make                 kiosk3270-dump (any computer: try it, save a screenshot)
#   make kiosk3270       the framebuffer client (Linux, e.g. Raspberry Pi OS)
#   sudo make install    install it, its service and a settings file (Linux)
#   make data            regenerate src/font_data.c and src/charset.c
CC ?= cc
CFLAGS ?= -O2 -Wall -Wextra -std=c11 -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE
CORE = src/tn3270.c src/render.c src/font.c src/font_data.c src/charset.c
HDRS = $(wildcard src/*.h)
PREFIX ?= /usr/local
CONF ?= /boot/firmware/kiosk3270.conf

all: kiosk3270-dump

kiosk3270-dump: $(CORE) src/main_dump.c $(HDRS)
	$(CC) $(CFLAGS) -o $@ $(CORE) src/main_dump.c -lm

kiosk3270: $(CORE) src/main_linux.c $(HDRS)
	$(CC) $(CFLAGS) -o $@ $(CORE) src/main_linux.c -lm

install: kiosk3270
	install -m 755 kiosk3270 $(PREFIX)/bin/kiosk3270
	install -m 644 pi/kiosk3270.service /etc/systemd/system/kiosk3270.service
	[ -e $(CONF) ] || install -m 644 pi/kiosk3270.conf $(CONF)
	systemctl daemon-reload

data:
	python3 tools/mkdata.py

clean:
	rm -f kiosk3270 kiosk3270-dump

.PHONY: all install data clean
