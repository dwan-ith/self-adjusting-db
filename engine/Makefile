CC      ?= gcc
CFLAGS  ?= -std=c11 -O2 -march=native -Wall -Wextra
INC      = -Iinclude
CORE     = src/zipzip.c src/splay.c src/btree.c src/bzz.c
DISK     = src/nstore.c src/wal.c src/szz.c src/dbt.c

all: build/test_zipzip build/bench_lookup build/bench_concurrent build/sim_tier \n     build/test_nstore build/test_szz build/test_dbt build/bench_real

build:
	mkdir -p build results

build/test_zipzip: $(CORE) tests/test_zipzip.c | build
	$(CC) $(CFLAGS) $(INC) $^ -lm -o $@

build/bench_lookup: $(CORE) bench/bench_lookup.c | build
	$(CC) $(CFLAGS) $(INC) $^ -lm -o $@

build/bench_concurrent: $(CORE) bench/bench_concurrent.c | build
	$(CC) $(CFLAGS) -pthread $(INC) $^ -lm -o $@

build/sim_tier: src/bzz.c bench/sim_tier.c | build
	$(CC) $(CFLAGS) $(INC) $^ -lm -o $@

build/test_nstore: src/nstore.c src/wal.c tests/test_nstore.c | build
	$(CC) $(CFLAGS) $(INC) $^ -o $@

build/test_szz: src/nstore.c src/wal.c src/szz.c tests/test_szz.c | build
	$(CC) $(CFLAGS) $(INC) $^ -lm -o $@

build/test_dbt: src/nstore.c src/wal.c src/dbt.c tests/test_dbt.c | build
	$(CC) $(CFLAGS) $(INC) $^ -o $@

build/bench_real: $(DISK) bench/bench_real.c | build
	$(CC) $(CFLAGS) $(INC) $^ -lm -o $@

test: build/test_zipzip build/test_nstore build/test_szz build/test_dbt
	./build/test_zipzip
	./build/test_nstore
	./build/test_dbt
	./build/test_szz

bench: build/bench_lookup build/bench_concurrent build/sim_tier
	./build/bench_lookup 20 2000000 3 results/bench_lookup_v3.csv 1.0 5
	./build/bench_concurrent 20 8000000 8 results/bench_concurrent.csv
	./build/sim_tier 20 4000000 results/sim_tier.csv

# Real-system matrix (about an hour; needs ~600 MB free in data/)
bench-real: build/bench_real
	mkdir -p data
	SZZ_BAND=7 ./build/bench_real load szz 20 120 data/L20_szz
	./build/bench_real load btree 20 120 data/L20_btree
	cp data/L20_btree.db data/L20_twotree.db
	./bench/run_real.sh

clean:
	rm -rf build

.PHONY: all test bench bench-real clean
