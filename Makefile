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

build/libruleset1.a: game/ruleset1.c game/ruleset.h | build
	$(CC) $(CFLAGS) -c -o build/ruleset1.o game/ruleset1.c
	ar rcs $@ build/ruleset1.o

build/libruleset3.a: game/ruleset3.c game/ruleset3.h game/ruleset.h | build
	$(CC) $(CFLAGS) -c -o build/ruleset3.o game/ruleset3.c
	ar rcs $@ build/ruleset3.o

build/libruleset4.a: game/ruleset4.c game/ruleset4.h game/ruleset.h | build
	$(CC) $(CFLAGS) -c -o build/ruleset4.o game/ruleset4.c
	ar rcs $@ build/ruleset4.o

build/game: game/game.c session/session.c session/session.h build/libruleset1.a build/libruleset3.a build/libruleset4.a | build
	$(CC) $(CFLAGS) -o $@ game/game.c session/session.c build/libruleset1.a build/libruleset3.a build/libruleset4.a $(LDFLAGS) -lncurses

build/game_test: game/game_test.c | build
	$(CC) $(CFLAGS) -o $@ game/game_test.c

test: build/session_test build/game_test build/game
	./build/session_test
	./build/game_test

clean:
	rm -rf build
