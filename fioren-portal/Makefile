CC      ?= cc
CFLAGS  ?= -O2 -Wall -Wextra -Wno-unused-parameter
PREFIX  ?= /usr

GIO_CFLAGS := $(shell pkg-config --cflags gio-unix-2.0 gio-2.0 glib-2.0)
GIO_LIBS   := $(shell pkg-config --libs gio-unix-2.0 gio-2.0 glib-2.0)

.PHONY: all install clean

all: fioren-portal

fioren-portal: fioren-portal.c
	$(CC) $(CFLAGS) $(GIO_CFLAGS) fioren-portal.c -o $@ $(GIO_LIBS)

install: all
	install -Dm755 fioren-portal $(DESTDIR)$(PREFIX)/bin/fioren-portal
	install -Dm644 org.freedesktop.portal.Desktop.service $(DESTDIR)$(PREFIX)/share/dbus-1/services/org.freedesktop.portal.Desktop.service

clean:
	rm -f fioren-portal
