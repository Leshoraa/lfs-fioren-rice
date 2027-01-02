CC      ?= cc
CFLAGS  ?= -O2 -Wall -Wextra -Werror -pipe -std=c11
LDFLAGS ?= -Wl,-O1 -Wl,--as-needed
PREFIX  ?= /usr/local

.PHONY: all install clean

all: fioren-hwctl fioren-numpad fioren-volume fioren-brightness fioren-suspend fioren-xdg-open

fioren-hwctl: fioren-hwctl.c
	$(CC) $(CFLAGS) $(CPPFLAGS) $< -o $@ $(LDFLAGS)

fioren-numpad: fioren-numpad.c
	$(CC) $(CFLAGS) $(CPPFLAGS) $< -o $@ $(LDFLAGS) -lm

fioren-volume: fioren-volume.c
	$(CC) $(CFLAGS) $(CPPFLAGS) $< -o $@ $(LDFLAGS) -lasound -lm

fioren-brightness: fioren-brightness.c
	$(CC) $(CFLAGS) $(CPPFLAGS) $< -o $@ $(LDFLAGS) -lm

fioren-suspend: fioren-suspend.c
	$(CC) $(CFLAGS) $(CPPFLAGS) $< -o $@ $(LDFLAGS)

fioren-xdg-open: fioren-xdg-open.c
	$(CC) $(CFLAGS) $(CPPFLAGS) $< -o $@ $(LDFLAGS)

install: all
	install -D -m 755 fioren-hwctl $(DESTDIR)$(PREFIX)/bin/fioren-hwctl
	install -D -m 755 fioren-numpad $(DESTDIR)$(PREFIX)/sbin/fioren-numpad
	install -D -m 755 fioren-volume $(DESTDIR)$(PREFIX)/bin/volume
	install -D -m 755 fioren-brightness $(DESTDIR)$(PREFIX)/bin/brightness
	install -D -m 755 fioren-suspend $(DESTDIR)$(PREFIX)/sbin/fioren-suspend
	install -D -m 755 fioren-xdg-open $(DESTDIR)$(PREFIX)/bin/xdg-open

clean:
	rm -f fioren-hwctl fioren-numpad fioren-volume fioren-brightness fioren-suspend fioren-xdg-open
