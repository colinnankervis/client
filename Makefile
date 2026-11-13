# Client session and the lab login. Protocol layouts come from the protocol repo.
CC := cc
CFLAGS := -std=c11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. -I../protocol
LDFLAGS := -pthread

.PHONY: all test clean

all: build/session_test build/client

build:
	mkdir -p build

build/session_test: session/session.c session/session_test.c session/session.h | build
	$(CC) $(CFLAGS) -o $@ session/session.c session/session_test.c $(LDFLAGS)

build/libruleset5.a: rulesets/ruleset5/ruleset5.c rulesets/ruleset5/ruleset5.h rulesets/ruleset5/ruleset_contract.h rulesets/ruleset6/ruleset_contract.h client_config.h | build
	$(CC) $(CFLAGS) -c -o build/ruleset5.o rulesets/ruleset5/ruleset5.c
	ar rcs $@ build/ruleset5.o

build/libruleset6.a: rulesets/ruleset6/ruleset6.c rulesets/ruleset6/ruleset6.h rulesets/ruleset6/ruleset_contract.h client_config.h | build
	$(CC) $(CFLAGS) -c -o build/ruleset6.o rulesets/ruleset6/ruleset6.c
	ar rcs $@ build/ruleset6.o

build/client: client.c belief.c belief.h session/session.c session/session.h client_config.h build/libruleset5.a build/libruleset6.a | build
	$(CC) $(CFLAGS) -o $@ client.c belief.c session/session.c build/libruleset5.a build/libruleset6.a $(LDFLAGS) -lncurses

build/belief_test: belief_test.c belief.c belief.h | build
	$(CC) $(CFLAGS) -o $@ belief_test.c belief.c $(LDFLAGS)

build/client_test: client_test.c | build
	$(CC) $(CFLAGS) -o $@ client_test.c

test: build/session_test build/client_test build/belief_test build/client
	./build/session_test
	./build/client_test
	./build/belief_test

clean:
	rm -rf build
