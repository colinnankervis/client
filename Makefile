# Client session and the lab login. Protocol layouts come from the protocol repo.
CC := cc
CFLAGS := -std=c11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. -I../protocol
LDFLAGS := -pthread

.PHONY: all test clean

all: build/session_test build/game

build:
	mkdir -p build

build/session_test: session/session.c session/session_test.c session/session.h | build
	$(CC) $(CFLAGS) -o $@ session/session.c session/session_test.c $(LDFLAGS)

build/game: game/game.c game/ruleset.c game/ruleset.h session/session.c session/session.h | build
	$(CC) $(CFLAGS) -o $@ game/game.c game/ruleset.c session/session.c $(LDFLAGS) -lncurses

build/game_test: game/game_test.c | build
	$(CC) $(CFLAGS) -o $@ game/game_test.c

test: build/session_test build/game_test build/game
	./build/session_test
	./build/game_test

clean:
	rm -rf build
