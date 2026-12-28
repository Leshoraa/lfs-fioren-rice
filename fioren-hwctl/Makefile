CC      ?= cc
CFLAGS  ?= -O2 -Wall -Wextra -Werror -pipe -std=c11
LDFLAGS ?= -Wl,-O1 -Wl,--as-needed
PREFIX  ?= /usr/local

.PHONY: all install clean

all: fioren-hwctl fioren-numpad

fioren-hwctl: fioren-hwctl.c
	$(CC) $(CFLAGS) $(CPPFLAGS) $< -o $@ $(LDFLAGS)

fioren-numpad: fioren-numpad.c
	$(CC) $(CFLAGS) $(CPPFLAGS) $< -o $@ $(LDFLAGS) -lm

install: all
	install -D -m 755 fioren-hwctl $(DESTDIR)$(PREFIX)/bin/fioren-hwctl
	install -D -m 755 fioren-numpad $(DESTDIR)$(PREFIX)/sbin/fioren-numpad

clean:
	rm -f fioren-hwctl fioren-numpad
