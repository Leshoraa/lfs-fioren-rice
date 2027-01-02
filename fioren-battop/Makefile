CC      ?= cc
PREFIX  ?= /usr/local
CFLAGS  ?= -O2 -Wall -Wextra -Werror -pipe -std=c11
LDFLAGS ?= -Wl,-O1 -Wl,--as-needed

TARGET := battop

.PHONY: all install clean

all: $(TARGET)

$(TARGET): battop.c
	$(CC) $(CFLAGS) $< -o $@ $(LDFLAGS) -lm

install: $(TARGET)
	install -d -m 755 $(DESTDIR)$(PREFIX)/bin
	install -m 755 $(TARGET) $(DESTDIR)$(PREFIX)/bin/battop

clean:
	rm -f $(TARGET)
