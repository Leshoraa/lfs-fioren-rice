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

PKGS = wayland-client pangocairo pango cairo gobject-2.0 glib-2.0 xkbcommon zlib libpng16
HAVE_JPEG := $(shell pkg-config --exists libjpeg 2>/dev/null && echo 1 || echo 0)
ifeq ($(HAVE_JPEG),1)
PKGS += libjpeg
JPEG_DEF = -DFIOREN_HAVE_JPEG=1
else
JPEG_DEF = -DFIOREN_HAVE_JPEG=0
endif

CFLAGS = -O2 -Wall -Wextra -Wno-unused-parameter -Wno-format-truncation -I. -I$(GEN_DIR) $(JPEG_DEF) $(shell pkg-config --cflags $(PKGS))
LDFLAGS = $(shell pkg-config --libs $(PKGS)) -lm -lpthread

HDRS = config.h fs_ops.h zip_ops.h img_ops.h render.h stb_image.h

all: fioren-fm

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

fioren-fm: fioren-fm.c $(HDRS) $(GEN_H) $(GEN_C)
	$(CC) $(CFLAGS) fioren-fm.c $(GEN_C) -o fioren-fm $(LDFLAGS)

install: fioren-fm
	install -d $(DESTDIR)/usr/bin
	install -m 755 fioren-fm $(DESTDIR)/usr/bin/fioren-fm

clean:
	rm -rf $(GEN_DIR) fioren-fm

.PHONY: all install clean
