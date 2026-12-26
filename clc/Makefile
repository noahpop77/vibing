CC     ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Wpedantic
PREFIX ?= /usr/local

SRCS := src/clc.c src/platform_linux.c

all: clc

clc: $(SRCS) src/platform.h
	$(CC) $(CFLAGS) -Isrc -o $@ $(SRCS) $(LDFLAGS)

install: clc
	install -d "$(DESTDIR)$(PREFIX)/bin"
	install -m 755 clc "$(DESTDIR)$(PREFIX)/bin/clc"

uninstall:
	rm -f "$(DESTDIR)$(PREFIX)/bin/clc"

clean:
	rm -f clc

.PHONY: all install uninstall clean
