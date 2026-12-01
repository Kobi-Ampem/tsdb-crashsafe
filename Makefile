# tsdb-crashsafe build. `make test` builds with AddressSanitizer and UndefinedBehaviorSanitizer
# and runs every test program; `make` builds the optimised library.

CC      ?= gcc
CFLAGS  ?= -O2 -g
WARN    := -std=c11 -Wall -Wextra -Wpedantic -Wshadow -Werror -D_POSIX_C_SOURCE=200809L
SAN     := -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all
INC     := -Iinclude -Isrc

SRC     := $(wildcard src/*.c)
OBJ     := $(SRC:src/%.c=build/obj/%.o)
TESTS   := $(wildcard tests/test_*.c)
TESTBIN := $(TESTS:tests/%.c=build/san/%)
TOOLS   := $(wildcard tools/*.c)

.PHONY: all test clean
all: build/libtsdb.a $(TOOLS:tools/%.c=build/%)

build/obj/%.o: src/%.c $(wildcard include/*.h src/*.h) | build/obj
	$(CC) $(CFLAGS) $(WARN) $(INC) -c $< -o $@

build/libtsdb.a: $(OBJ)
	ar rcs $@ $^

# Each test is linked against every source file, all built with sanitizers.
build/san/%: tests/%.c $(SRC) $(wildcard include/*.h src/*.h tests/*.h) | build/san
	@$(CC) $(SAN) $(WARN) $(INC) $< $(SRC) -o $@ -lm

# Tools: an optimised build for experiments and a sanitizer build for tests.
build/%: tools/%.c build/libtsdb.a
	$(CC) $(CFLAGS) $(WARN) $(INC) $< build/libtsdb.a -o $@ -lm

build/san/%: tools/%.c $(SRC) $(wildcard include/*.h src/*.h) | build/san
	@$(CC) $(SAN) $(WARN) $(INC) $< $(SRC) -o $@ -lm

# A short crash-trial run is part of every test; experiments run many more.
test: $(TESTBIN) build/san/crashtest
	@set -e; for t in $(TESTBIN); do echo "== $$t"; $$t; done
	build/san/crashtest --trials 300

build/obj build/san:
	mkdir -p $@

clean:
	rm -rf build
