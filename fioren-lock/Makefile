CC       ?= cc
PREFIX   ?= /usr/local
PKGCFG   := pkg-config
PKGS     := wayland-client cairo pangocairo pango gobject-2.0 glib-2.0 xkbcommon openssl
CFLAGS   ?= -O2 -Wall -Wextra -Werror=implicit -pipe
LDFLAGS  ?= -Wl,-O1 -Wl,--as-needed
WSCAN    := $(shell $(PKGCFG) --variable=wayland_scanner wayland-scanner)
WPROTO   := $(shell $(PKGCFG) --variable=pkgdatadir wayland-protocols)

GEN := gen/ext-session-lock-v1-client-protocol.h \
       gen/ext-session-lock-v1-client-protocol.c \
       gen/wlr-output-power-management-unstable-v1-client-protocol.h \
       gen/wlr-output-power-management-unstable-v1-client-protocol.c

.PHONY: all install clean

all: fioren-lock fioren-lock-auth

gen/ext-session-lock-v1-client-protocol.h:
	@mkdir -p gen
	$(WSCAN) client-header $(WPROTO)/staging/ext-session-lock/ext-session-lock-v1.xml $@

gen/ext-session-lock-v1-client-protocol.c:
	@mkdir -p gen
	$(WSCAN) private-code $(WPROTO)/staging/ext-session-lock/ext-session-lock-v1.xml $@

gen/wlr-output-power-management-unstable-v1-client-protocol.h: wlr-output-power-management-unstable-v1.xml
	@mkdir -p gen
	$(WSCAN) client-header $< $@

gen/wlr-output-power-management-unstable-v1-client-protocol.c: wlr-output-power-management-unstable-v1.xml
	@mkdir -p gen
	$(WSCAN) private-code $< $@

fioren-lock: fioren-lock.c ../fioren-bar/stb_image.h ../fioren-bar/fioren_http.h $(GEN)
	$(CC) $(CFLAGS) -I. -Igen $(shell $(PKGCFG) --cflags $(PKGS)) \
		fioren-lock.c \
		gen/ext-session-lock-v1-client-protocol.c \
		gen/wlr-output-power-management-unstable-v1-client-protocol.c \
		-o $@ $(LDFLAGS) $(shell $(PKGCFG) --libs $(PKGS)) -ljpeg -lm

fioren-lock-auth: fioren-lock-auth.c
	$(CC) $(CFLAGS) -std=c11 fioren-lock-auth.c -o $@ $(LDFLAGS) -lcrypt

install: all
	install -D -m 0755 fioren-lock $(DESTDIR)$(PREFIX)/bin/fioren-lock
	install -D -o root -g root -m 4755 fioren-lock-auth $(DESTDIR)$(PREFIX)/libexec/fioren-lock-auth

clean:
	rm -rf gen fioren-lock fioren-lock-auth
