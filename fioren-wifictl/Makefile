CC      ?= cc
CFLAGS  ?= -O2 -Wall -Wextra -Werror -pipe -std=c11
LDFLAGS ?= -Wl,-O1 -Wl,--as-needed
PREFIX  ?= /usr/local

.PHONY: all install clean

all: fioren-wifictl

fioren-wifictl: fioren-wifictl.c
	$(CC) $(CFLAGS) $(CPPFLAGS) $< -o $@ $(LDFLAGS)

install: all
	install -D -m 755 fioren-wifictl $(DESTDIR)$(PREFIX)/sbin/fioren-wifictl

clean:
	rm -f fioren-wifictl
