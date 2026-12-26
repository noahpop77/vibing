CC     ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Wpedantic
PREFIX ?= /usr/local

SRCS := src/main.c src/notes.c src/tui.c

all: zdrive

zdrive: $(SRCS) src/zdrive.h
	$(CC) $(CFLAGS) -Isrc -o $@ $(SRCS) $(LDFLAGS)

install: zdrive
	install -d "$(DESTDIR)$(PREFIX)/bin"
	install -m 755 zdrive "$(DESTDIR)$(PREFIX)/bin/zdrive"

uninstall:
	rm -f "$(DESTDIR)$(PREFIX)/bin/zdrive"

clean:
	rm -f zdrive

.PHONY: all install uninstall clean
