# Client session. Protocol layouts are included from the protocol repo.
CC := cc
CFLAGS := -std=c11 -D_GNU_SOURCE -Wall -Wextra -Werror -I../protocol
LDFLAGS := -pthread

.PHONY: all test clean

all: build/session_test

build:
	mkdir -p build

build/session_test: session/session.c session/session_test.c session/session.h | build
	$(CC) $(CFLAGS) -o $@ session/session.c session/session_test.c $(LDFLAGS)

test: build/session_test
	./build/session_test

clean:
	rm -rf build
