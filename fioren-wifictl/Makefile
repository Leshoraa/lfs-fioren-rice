CC      ?= cc
CFLAGS  ?= -O2 -Wall -Wextra -Werror -pipe -std=c11
LDFLAGS ?= -Wl,-O1 -Wl,--as-needed
PREFIX  ?= /usr/local

.PHONY: all install clean

all: fioren-wifictl wifi-tui

fioren-wifictl: fioren-wifictl.c
	$(CC) $(CFLAGS) $(CPPFLAGS) $< -o $@ $(LDFLAGS)

wifi-tui: wifi-tui.c
	$(CC) $(CFLAGS) $(CPPFLAGS) $< -o $@ $(LDFLAGS)

install: all
	install -D -m 755 fioren-wifictl $(DESTDIR)$(PREFIX)/sbin/fioren-wifictl
	install -D -m 755 wifi-tui $(DESTDIR)$(PREFIX)/sbin/wifi-tui

clean:
	rm -f fioren-wifictl wifi-tui
