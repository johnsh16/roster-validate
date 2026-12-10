# Local build and tests (Linux, macOS, PASE with gcc). The IBM i ILE build is
# ibmi/build.sh.
CC      ?= cc
CFLAGS  ?= -O2 -g
WARN    := -std=c99 -Wall -Wextra -pedantic -Wshadow -Wno-unused-parameter
SRC     := src/util.c src/io.c src/tables.c src/decode.c src/csv.c src/regex.c \
           src/json.c src/transform.c src/config.c src/dedup.c src/validate.c src/msg.c
BIN     := build/roster-validate
# roster-clean: the cleaned CSV only, records read with libcsv (vendored,
# compiled as it is, without the project's warning flags).
LIBCSV  := third_party/libcsv
CLEAN   := build/roster-clean
CLEAN_SRC := src/csv_libcsv.c src/clean_cli.c

all: $(BIN) $(CLEAN)

build:
	mkdir -p build

$(BIN): $(SRC) src/cli.c src/rv.h | build
	$(CC) $(CFLAGS) $(WARN) -o $@ $(SRC) src/cli.c -lm

build/libcsv.o: $(LIBCSV)/libcsv.c $(LIBCSV)/csv.h | build
	$(CC) $(CFLAGS) -w -c -o $@ $(LIBCSV)/libcsv.c

$(CLEAN): $(SRC) $(CLEAN_SRC) src/rv.h build/libcsv.o | build
	$(CC) $(CFLAGS) $(WARN) -I$(LIBCSV) -o $@ $(SRC) $(CLEAN_SRC) build/libcsv.o -lm

build/test-unit: $(SRC) tests/unit.c src/rv.h | build
	$(CC) $(CFLAGS) $(WARN) -Isrc -o $@ $(SRC) tests/unit.c -lm

# Address and undefined-behaviour sanitizers.
build/asan/roster-validate: $(SRC) src/cli.c src/rv.h
	mkdir -p build/asan
	$(CC) -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer $(WARN) -o $@ $(SRC) src/cli.c -lm

build/asan/roster-clean: $(SRC) $(CLEAN_SRC) src/rv.h $(LIBCSV)/libcsv.c $(LIBCSV)/csv.h
	mkdir -p build/asan
	$(CC) -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer $(WARN) -I$(LIBCSV) -o $@ $(SRC) $(CLEAN_SRC) $(LIBCSV)/libcsv.c -lm -Wno-unused-but-set-variable

build/asan/test-unit: $(SRC) tests/unit.c src/rv.h
	mkdir -p build/asan
	$(CC) -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer $(WARN) -Isrc -o $@ $(SRC) tests/unit.c -lm

# The CLOB entry point (src/ile_clob.sqlc) against an in-memory LOB mock.
build/ile_clob_mock.c: src/ile_clob.sqlc tests/sqlc_mock.py | build
	python3 tests/sqlc_mock.py src/ile_clob.sqlc $@

build/clob-driver: $(SRC) build/ile_clob_mock.c tests/clob_driver.c tests/clob_mock.h src/rv.h
	$(CC) $(CFLAGS) $(WARN) -Isrc -Itests -Dmain=clob_main -c -o build/ile_clob_mock.o build/ile_clob_mock.c
	$(CC) $(CFLAGS) $(WARN) -Isrc -Itests -o $@ $(SRC) build/ile_clob_mock.o tests/clob_driver.c -lm

# The same, with a 300 KB CLOB limit, to test an error CSV too large to return.
build/clob-driver-small: $(SRC) build/ile_clob_mock.c tests/clob_driver.c tests/clob_mock.h src/rv.h
	$(CC) $(CFLAGS) $(WARN) -Isrc -Itests -Dmain=clob_main -DCLOB_MAX=300000L -c -o build/ile_clob_mock_small.o build/ile_clob_mock.c
	$(CC) $(CFLAGS) $(WARN) -Isrc -Itests -o $@ $(SRC) build/ile_clob_mock_small.o tests/clob_driver.c -lm

test: $(BIN) $(CLEAN) build/test-unit build/clob-driver build/clob-driver-small
	./build/test-unit
	python3 tests/test_cli.py $(BIN)
	python3 tests/test_clean.py $(CLEAN) $(BIN)
	python3 tests/test_regex_diff.py build/test-unit 20000
	sh tools/check_ile_rules.sh

ASAN := -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer

build/asan/clob-driver: $(SRC) build/ile_clob_mock.c tests/clob_driver.c tests/clob_mock.h src/rv.h
	mkdir -p build/asan
	$(CC) $(ASAN) $(WARN) -Isrc -Itests -Dmain=clob_main -c -o build/asan/ile_clob_mock.o build/ile_clob_mock.c
	$(CC) $(ASAN) $(WARN) -Isrc -Itests -o $@ $(SRC) build/asan/ile_clob_mock.o tests/clob_driver.c -lm

build/asan/clob-driver-small: $(SRC) build/ile_clob_mock.c tests/clob_driver.c tests/clob_mock.h src/rv.h
	mkdir -p build/asan
	$(CC) $(ASAN) $(WARN) -Isrc -Itests -Dmain=clob_main -DCLOB_MAX=300000L -c -o build/asan/ile_clob_mock_small.o build/ile_clob_mock.c
	$(CC) $(ASAN) $(WARN) -Isrc -Itests -o $@ $(SRC) build/asan/ile_clob_mock_small.o tests/clob_driver.c -lm

test-asan: build/asan/roster-validate build/asan/roster-clean build/asan/test-unit build/asan/clob-driver build/asan/clob-driver-small
	./build/asan/test-unit
	python3 tests/test_cli.py build/asan/roster-validate
	python3 tests/test_clean.py build/asan/roster-clean build/asan/roster-validate

# Throughput on generated rosters (see docs/PERFORMANCE.md).
bench: $(BIN)
	python3 tools/bench.py $(BIN) 200000 3

clean:
	rm -rf build

.PHONY: all test test-asan bench clean
