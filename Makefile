CC ?= cc
AS ?= as
AR ?= ar
CFLAGS ?= -O2 -Wall -Wextra
CPPFLAGS ?= -Iinclude
PREFIX ?= /usr/local
DESTDIR ?=

all: libuhttp.a examples/hello examples/tour

server: uhttp.s
	./compile

uhttp.o: uhttp.s
	$(AS) --defsym UHTTP_NO_START=1 -o $@ $<

libuhttp.a: uhttp.o
	$(AR) rcs $@ $<

examples/hello: examples/hello.c libuhttp.a include/uhttp.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ examples/hello.c libuhttp.a

examples/tour: examples/tour.c libuhttp.a include/uhttp.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ examples/tour.c libuhttp.a

test:
	./tests/run_tests.sh

install: libuhttp.a include/uhttp.h
	install -d "$(DESTDIR)$(PREFIX)/include" "$(DESTDIR)$(PREFIX)/lib"
	install -m 644 include/uhttp.h "$(DESTDIR)$(PREFIX)/include/uhttp.h"
	install -m 644 libuhttp.a "$(DESTDIR)$(PREFIX)/lib/libuhttp.a"

clean:
	rm -f uhttp.o libuhttp.a examples/hello examples/tour server server.o

.PHONY: all server test install clean
