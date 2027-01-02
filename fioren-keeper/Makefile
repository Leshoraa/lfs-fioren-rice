CC      ?= cc
PREFIX  ?= /usr/local
CFLAGS  ?= -O2 -Wall -Wextra -Werror -pipe -std=c11
LDFLAGS ?= -Wl,-O1 -Wl,--as-needed

TARGET := fioren-keeper

.PHONY: all install clean

all: $(TARGET)

$(TARGET): fioren-keeper.c
	$(CC) $(CFLAGS) $< -o $@ $(LDFLAGS) -lm

install: $(TARGET)
	install -d -m 755 $(DESTDIR)$(PREFIX)/bin
	install -m 755 $(TARGET) $(DESTDIR)$(PREFIX)/bin/fioren-keeper

clean:
	rm -f $(TARGET)
