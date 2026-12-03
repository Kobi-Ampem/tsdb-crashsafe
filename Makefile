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
	@$(MAKE) --no-print-directory fuzz FUZZ_RUNS=3000

# Benchmarks (not part of `all`: the SQLite baseline needs libsqlite3). Link against the
# development library when it is installed, else the runtime library directly.
SQLITE_LIB ?= $(if $(wildcard /usr/include/sqlite3.h),-lsqlite3,-l:libsqlite3.so.0)
.PHONY: bench
bench: build/bench build/bench_sqlite

build/bench: bench/bench.c build/libtsdb.a
	$(CC) $(CFLAGS) $(WARN) $(INC) $< build/libtsdb.a -o $@ -lm

build/bench_sqlite: bench/bench_sqlite.c bench/sqlite_api.h
	$(CC) $(CFLAGS) $(WARN) -Ibench $< -o $@ -lm $(SQLITE_LIB)

# Fuzzing. `make fuzz` runs each target with the mutation driver under the sanitizers (gcc or
# clang); `make libfuzzer CC=clang` builds real coverage-guided libFuzzer binaries.
FUZZ := $(wildcard fuzz/fuzz_*.c)

FUZZ_FLAGS := -DFUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION

build/san/fuzz_%: fuzz/fuzz_%.c fuzz/driver.c $(SRC) $(wildcard src/*.h include/*.h) | build/san
	@$(CC) $(SAN) $(WARN) $(FUZZ_FLAGS) $(INC) $< fuzz/driver.c $(SRC) -o $@ -lm

build/libfuzzer/fuzz_%: fuzz/fuzz_%.c $(SRC) $(wildcard src/*.h include/*.h)
	@mkdir -p build/libfuzzer
	$(CC) -g -O1 -fsanitize=fuzzer,address,undefined $(WARN) $(FUZZ_FLAGS) $(INC) $< $(SRC) -o $@ -lm

FUZZ_RUNS ?= 20000
.PHONY: fuzz libfuzzer
fuzz: $(FUZZ:fuzz/%.c=build/san/%)
	@set -e; for t in $^; do $$t --runs $(FUZZ_RUNS); done

libfuzzer: $(FUZZ:fuzz/%.c=build/libfuzzer/%)

build/obj build/san:
	mkdir -p $@

clean:
	rm -rf build
