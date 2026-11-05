# Client session and the lab login. Protocol layouts come from the protocol repo.
CC := cc
CFLAGS := -std=c11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. -I../protocol
LDFLAGS := -pthread

.PHONY: all test clean

all: build/session_test build/cclient

build:
	mkdir -p build

build/session_test: session/session.c session/session_test.c session/session.h | build
	$(CC) $(CFLAGS) -o $@ session/session.c session/session_test.c $(LDFLAGS)

build/libruleset5.a: rulesets/ruleset5/ruleset5.c rulesets/ruleset5/ruleset5.h rulesets/ruleset5/ruleset_contract.h game/client_config.h | build
	$(CC) $(CFLAGS) -c -o build/ruleset5.o rulesets/ruleset5/ruleset5.c
	ar rcs $@ build/ruleset5.o

build/cclient: game/game.c session/session.c session/session.h game/client_config.h build/libruleset5.a | build
	$(CC) $(CFLAGS) -o $@ game/game.c session/session.c build/libruleset5.a $(LDFLAGS) -lncurses

build/game_test: game/game_test.c | build
	$(CC) $(CFLAGS) -o $@ game/game_test.c

test: build/session_test build/game_test build/cclient
	./build/session_test
	./build/game_test

clean:
	rm -rf build
