# Local build and tests (Linux, macOS, PASE with gcc). The IBM i ILE build is
# ibmi/build.sh.
CC      ?= cc
CFLAGS  ?= -O2 -g
WARN    := -std=c99 -Wall -Wextra -pedantic -Wshadow -Wno-unused-parameter
SRC     := src/util.c src/io.c src/tables.c src/decode.c src/csv.c src/regex.c \
           src/json.c src/transform.c src/config.c src/dedup.c src/validate.c src/msg.c
BIN     := build/roster-validate

all: $(BIN)

build:
	mkdir -p build

$(BIN): $(SRC) src/cli.c src/rv.h | build
	$(CC) $(CFLAGS) $(WARN) -o $@ $(SRC) src/cli.c -lm

build/test-unit: $(SRC) tests/unit.c src/rv.h | build
	$(CC) $(CFLAGS) $(WARN) -Isrc -o $@ $(SRC) tests/unit.c -lm

# Address and undefined-behaviour sanitizers.
build/asan/roster-validate: $(SRC) src/cli.c src/rv.h
	mkdir -p build/asan
	$(CC) -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer $(WARN) -o $@ $(SRC) src/cli.c -lm

build/asan/test-unit: $(SRC) tests/unit.c src/rv.h
	mkdir -p build/asan
	$(CC) -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer $(WARN) -Isrc -o $@ $(SRC) tests/unit.c -lm

test: $(BIN) build/test-unit
	./build/test-unit
	python3 tests/test_cli.py $(BIN)
	python3 tests/test_regex_diff.py build/test-unit 20000
	sh tools/check_ile_rules.sh

test-asan: build/asan/roster-validate build/asan/test-unit
	./build/asan/test-unit
	python3 tests/test_cli.py build/asan/roster-validate

# Throughput on generated rosters (see docs/PERFORMANCE.md).
bench: $(BIN)
	python3 tools/bench.py $(BIN) 200000 3

clean:
	rm -rf build

.PHONY: all test test-asan bench clean
