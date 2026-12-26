CC       = cc
PREFIX   = /usr
PKGCFG   = pkg-config
PKGS     = wayland-client cairo pangocairo pango gobject-2.0 alsa xkbcommon
CFLAGS  ?= -O2 -Wall -Wextra -Wno-unused-parameter
WSCAN   := $(shell $(PKGCFG) --variable=wayland_scanner wayland-scanner)
WPROTO  := $(shell $(PKGCFG) --variable=pkgdatadir wayland-protocols)

GEN = gen/xdg-shell-client-protocol.h \
      gen/xdg-shell-client-protocol.c \
      gen/wlr-layer-shell-unstable-v1-client-protocol.h \
      gen/wlr-layer-shell-unstable-v1-client-protocol.c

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

fioren-bar: fioren-bar.c proto.h $(GEN)
	$(CC) $(CFLAGS) -I. -Igen $(shell $(PKGCFG) --cflags $(PKGS)) \
		fioren-bar.c gen/wlr-layer-shell-unstable-v1-client-protocol.c gen/xdg-shell-client-protocol.c \
		-o fioren-bar $(shell $(PKGCFG) --libs $(PKGS)) -lm

install: fioren-bar
	install -m 755 fioren-bar $(DESTDIR)$(PREFIX)/bin/fioren-bar

clean:
	rm -rf gen fioren-bar

.PHONY: all install clean
