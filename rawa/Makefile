CC     ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Wpedantic
PREFIX ?= /usr/local

SRCS := src/main.c src/notes.c src/tui.c

all: rawa

rawa: $(SRCS) src/rawa.h
	$(CC) $(CFLAGS) -Isrc -o $@ $(SRCS) $(LDFLAGS)

install: rawa
	install -d "$(DESTDIR)$(PREFIX)/bin"
	install -m 755 rawa "$(DESTDIR)$(PREFIX)/bin/rawa"

uninstall:
	rm -f "$(DESTDIR)$(PREFIX)/bin/rawa"

clean:
	rm -f rawa

.PHONY: all install uninstall clean
