CC       = cc
PREFIX   = /usr
PKGCFG   = pkg-config
PKGS     = wayland-client cairo pangocairo pango gobject-2.0 gio-2.0 alsa xkbcommon openssl
CFLAGS  ?= -O2 -Wall -Wextra -Wno-unused-parameter
WSCAN   := $(shell $(PKGCFG) --variable=wayland_scanner wayland-scanner)
WPROTO  := $(shell $(PKGCFG) --variable=pkgdatadir wayland-protocols)

GEN = gen/xdg-shell-client-protocol.h \
      gen/xdg-shell-client-protocol.c \
      gen/wlr-layer-shell-unstable-v1-client-protocol.h \
      gen/wlr-layer-shell-unstable-v1-client-protocol.c \
      gen/viewporter-client-protocol.h \
      gen/viewporter-client-protocol.c \
      gen/fractional-scale-v1-client-protocol.h \
      gen/fractional-scale-v1-client-protocol.c \
      gen/ext-data-control-v1-client-protocol.h \
      gen/ext-data-control-v1-client-protocol.c

all: fioren-bar

gen/xdg-shell-client-protocol.h:
	@mkdir -p gen
	$(WSCAN) client-header $(WPROTO)/stable/xdg-shell/xdg-shell.xml $@

gen/xdg-shell-client-protocol.c:
	@mkdir -p gen
	$(WSCAN) private-code $(WPROTO)/stable/xdg-shell/xdg-shell.xml $@

gen/wlr-layer-shell-unstable-v1-client-protocol.h: wlr-layer-shell-unstable-v1.xml
	@mkdir -p gen
	$(WSCAN) client-header wlr-layer-shell-unstable-v1.xml $@

gen/wlr-layer-shell-unstable-v1-client-protocol.c: wlr-layer-shell-unstable-v1.xml
	@mkdir -p gen
	$(WSCAN) private-code wlr-layer-shell-unstable-v1.xml $@

gen/viewporter-client-protocol.h:
	@mkdir -p gen
	$(WSCAN) client-header $(WPROTO)/stable/viewporter/viewporter.xml $@

gen/viewporter-client-protocol.c:
	@mkdir -p gen
	$(WSCAN) private-code $(WPROTO)/stable/viewporter/viewporter.xml $@

gen/fractional-scale-v1-client-protocol.h:
	@mkdir -p gen
	$(WSCAN) client-header $(WPROTO)/staging/fractional-scale/fractional-scale-v1.xml $@

gen/fractional-scale-v1-client-protocol.c:
	@mkdir -p gen
	$(WSCAN) private-code $(WPROTO)/staging/fractional-scale/fractional-scale-v1.xml $@

gen/ext-data-control-v1-client-protocol.h: ext-data-control-v1.xml
	@mkdir -p gen
	$(WSCAN) client-header ext-data-control-v1.xml $@

gen/ext-data-control-v1-client-protocol.c: ext-data-control-v1.xml
	@mkdir -p gen
	$(WSCAN) private-code ext-data-control-v1.xml $@

fioren-bar: fioren-bar.c config.h launcher.h notify.h control.h power.h wifi.h palette.h wallpaper.h clipboard.h stb_image.h proto.h fioren_http.h $(GEN)
	$(CC) $(CFLAGS) -I. -Igen $(shell $(PKGCFG) --cflags $(PKGS)) \
		fioren-bar.c \
		gen/wlr-layer-shell-unstable-v1-client-protocol.c \
		gen/xdg-shell-client-protocol.c \
		gen/viewporter-client-protocol.c \
		gen/fractional-scale-v1-client-protocol.c \
		gen/ext-data-control-v1-client-protocol.c \
		-o fioren-bar $(shell $(PKGCFG) --libs $(PKGS)) -lm

install: fioren-bar
	install -m 755 fioren-bar $(DESTDIR)$(PREFIX)/bin/fioren-bar
	@if [ -f ../etc/fioren-bar/config.conf ] && [ ! -f $(DESTDIR)/etc/fioren-bar/config.conf ]; then \
		install -d -m 755 $(DESTDIR)/etc/fioren-bar; \
		install -m 644 ../etc/fioren-bar/config.conf $(DESTDIR)/etc/fioren-bar/config.conf; \
	fi

clean:
	rm -rf gen fioren-bar

.PHONY: all install clean
