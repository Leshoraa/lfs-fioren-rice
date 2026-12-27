CC      ?= cc
SCANNER ?= wayland-scanner
PKGS    := wayland-client libavcodec libavformat libavutil libswscale libswresample libpipewire-0.3
CFLAGS  ?= -O2 -Wall -Wextra -Wno-unused-parameter -pthread
CPPFLAGS += -I. -Igen $(shell pkg-config --cflags $(PKGS))
LDLIBS  += $(shell pkg-config --libs $(PKGS)) -lm -pthread

GEN_H := gen/wlr-screencopy-unstable-v1-client-protocol.h
GEN_C := gen/wlr-screencopy-unstable-v1-client-protocol.c

.PHONY: all clean install

all: fioren-rec

gen:
	@mkdir -p gen

$(GEN_H): wlr-screencopy-unstable-v1.xml | gen
	$(SCANNER) client-header $< $@

$(GEN_C): wlr-screencopy-unstable-v1.xml | gen
	$(SCANNER) private-code $< $@

fioren-rec: fioren-rec.c $(GEN_H) $(GEN_C)
	$(CC) $(CFLAGS) $(CPPFLAGS) fioren-rec.c $(GEN_C) -o $@ $(LDLIBS)

install: fioren-rec
	install -Dm 755 fioren-rec $(DESTDIR)/usr/bin/fioren-rec

clean:
	rm -rf gen fioren-rec
