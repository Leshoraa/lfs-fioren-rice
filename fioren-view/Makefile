CC = cc
WAYLAND_SCANNER = wayland-scanner
PROTO_DIR := $(shell pkg-config --variable=pkgdatadir wayland-protocols 2>/dev/null)

XDG_XML  := $(PROTO_DIR)/stable/xdg-shell/xdg-shell.xml
VP_XML   := $(PROTO_DIR)/stable/viewporter/viewporter.xml
FRAC_XML := $(PROTO_DIR)/staging/fractional-scale/fractional-scale-v1.xml

GEN_DIR = gen
GEN_C = $(GEN_DIR)/xdg-shell-client-protocol.c \
        $(GEN_DIR)/viewporter-client-protocol.c \
        $(GEN_DIR)/fractional-scale-v1-client-protocol.c
GEN_H = $(GEN_DIR)/xdg-shell-client-protocol.h \
        $(GEN_DIR)/viewporter-client-protocol.h \
        $(GEN_DIR)/fractional-scale-v1-client-protocol.h

PKGS = wayland-client pangocairo pango cairo gobject-2.0 glib-2.0 xkbcommon libpng16 libjpeg libwebp libpipewire-0.3
CFLAGS = -O3 -Wall -Wextra -Wno-unused-parameter -Wno-format-truncation -I. -I$(GEN_DIR) -I../fioren-bar $(shell pkg-config --cflags $(PKGS))
LDFLAGS = $(shell pkg-config --libs $(PKGS)) -lm -lpthread

PREFIX ?= /usr

all: fioren-view

$(GEN_DIR):
	mkdir -p $(GEN_DIR)

$(GEN_DIR)/xdg-shell-client-protocol.h: $(XDG_XML) | $(GEN_DIR)
	$(WAYLAND_SCANNER) client-header $< $@
$(GEN_DIR)/xdg-shell-client-protocol.c: $(XDG_XML) | $(GEN_DIR)
	$(WAYLAND_SCANNER) private-code $< $@

$(GEN_DIR)/viewporter-client-protocol.h: $(VP_XML) | $(GEN_DIR)
	$(WAYLAND_SCANNER) client-header $< $@
$(GEN_DIR)/viewporter-client-protocol.c: $(VP_XML) | $(GEN_DIR)
	$(WAYLAND_SCANNER) private-code $< $@

$(GEN_DIR)/fractional-scale-v1-client-protocol.h: $(FRAC_XML) | $(GEN_DIR)
	$(WAYLAND_SCANNER) client-header $< $@
$(GEN_DIR)/fractional-scale-v1-client-protocol.c: $(FRAC_XML) | $(GEN_DIR)
	$(WAYLAND_SCANNER) private-code $< $@

fioren-view: fioren-view.c view_render.h $(GEN_H) $(GEN_C)
	$(CC) $(CFLAGS) fioren-view.c $(GEN_C) -o fioren-view $(LDFLAGS)

install: fioren-view
	install -d $(DESTDIR)$(PREFIX)/bin
	install -m 755 fioren-view $(DESTDIR)$(PREFIX)/bin/fioren-view

clean:
	rm -rf $(GEN_DIR) fioren-view

.PHONY: all install clean
