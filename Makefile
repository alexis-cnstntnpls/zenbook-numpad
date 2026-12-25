CFLAGS ?= -O2 -g
PREFIX ?= /usr/local
SYSCONFDIR ?= /etc
UNITDIR ?= $(SYSCONFDIR)/systemd/system
BINDIR = $(PREFIX)/bin

ALL_CFLAGS = -std=gnu11 -D_GNU_SOURCE -Isrc -Wall -Wextra -Wshadow $(CPPFLAGS) $(CFLAGS)

all: zenbook-numpad

zenbook-numpad: src/main.c src/numpad.c src/numpad.h
	$(CC) $(ALL_CFLAGS) -DSYSCONFDIR='"$(SYSCONFDIR)"' $(LDFLAGS) -o $@ src/main.c src/numpad.c

test_numpad: tests/test_numpad.c src/numpad.c src/numpad.h
	$(CC) $(ALL_CFLAGS) $(LDFLAGS) -o $@ tests/test_numpad.c src/numpad.c

test: test_numpad
	./test_numpad

# An existing configuration is kept.
install: zenbook-numpad
	install -d $(DESTDIR)$(BINDIR) $(DESTDIR)$(SYSCONFDIR)
	install -m 755 zenbook-numpad $(DESTDIR)$(BINDIR)/
	test -e $(DESTDIR)$(SYSCONFDIR)/zenbook-numpad.conf || \
		install -m 644 data/zenbook-numpad.conf $(DESTDIR)$(SYSCONFDIR)/

install-systemd: install
	install -d $(DESTDIR)$(UNITDIR)
	sed 's|@BINDIR@|$(BINDIR)|' data/zenbook-numpad.service.in \
		> $(DESTDIR)$(UNITDIR)/zenbook-numpad.service
	chmod 644 $(DESTDIR)$(UNITDIR)/zenbook-numpad.service

uninstall:
	rm -f $(DESTDIR)$(BINDIR)/zenbook-numpad \
		$(DESTDIR)$(UNITDIR)/zenbook-numpad.service \
		$(DESTDIR)$(SYSCONFDIR)/zenbook-numpad.conf

clean:
	rm -f zenbook-numpad test_numpad

.PHONY: all test install install-systemd uninstall clean
