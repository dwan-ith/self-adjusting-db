CC      ?= gcc
CFLAGS  ?= -std=c11 -O2 -march=native -Wall -Wextra
INC      = -Iinclude
MEM      = src/zipzip.c src/splay.c src/btree.c src/bzz.c src/zz_fast.c src/art.c
STORE    = src/nstore.c src/wal.c
ADSE     = $(STORE) src/dbt.c src/sha256.c src/cbt.c src/szx.c src/zz_fast.c \
           src/disk_tree.c src/hot_hash.c src/hot_perleaf.c src/hot_btree.c \
           src/hot_treap.c src/hot_zz.c src/hot_zz_aug.c src/hot_index.c \
           src/freq_est.c src/cost_ctrl.c src/minisim.c src/ghost.c src/adse.c
DISK     = $(STORE) src/dbt.c src/szz.c src/szx.c src/sha256.c src/cbt.c src/cdb.c src/zzt.c src/zz_fast.c

TESTS = build/test_zipzip build/test_zz_fast_art build/test_nstore build/test_dbt \
        build/test_szz build/test_szx build/test_cbt build/test_cdb \
        build/test_canonical build/test_zzt build/test_adse build/test_hotindex \
        build/test_adse_mt build/test_crash build/test_crash_szx

BENCHES = build/bench_lookup build/bench_concurrent build/sim_tier \
          build/bench_real build/bench_real_trackA build/bench_cdb \
          build/bench_trackA build/bench_concurrent_trackA build/trace_conv \
          build/bench_adse build/bench_hotindex build/bench_adse_mt build/oracle_solver \
          build/bench_paper2_ablation

all: $(TESTS) $(BENCHES)

build:
	mkdir -p build results

build/test_zipzip: src/zipzip.c src/splay.c src/btree.c src/bzz.c tests/test_zipzip.c | build
	$(CC) $(CFLAGS) $(INC) $^ -lm -o $@

build/test_zz_fast_art: src/zz_fast.c src/art.c tests/test_zz_fast_art.c | build
	$(CC) $(CFLAGS) $(INC) $^ -lm -o $@

build/test_nstore: $(STORE) tests/test_nstore.c | build
	$(CC) $(CFLAGS) $(INC) $^ -o $@

build/test_dbt: $(STORE) src/dbt.c tests/test_dbt.c | build
	$(CC) $(CFLAGS) $(INC) $^ -o $@

build/test_szz: $(STORE) src/szz.c tests/test_szz.c | build
	$(CC) $(CFLAGS) $(INC) $^ -lm -o $@

build/test_szx: $(STORE) src/szx.c tests/test_szx.c | build
	$(CC) $(CFLAGS) $(INC) $^ -lm -o $@

build/test_cbt: $(STORE) src/sha256.c tests/test_cbt.c | build
	$(CC) $(CFLAGS) $(INC) $^ -lm -o $@

build/test_cdb: $(STORE) src/dbt.c src/sha256.c src/cbt.c src/cdb.c tests/test_cdb.c | build
	$(CC) $(CFLAGS) $(INC) $^ -lm -o $@

build/test_canonical: $(STORE) src/szx.c tests/test_canonical.c | build
	$(CC) $(CFLAGS) $(INC) $^ -lm -o $@

build/test_zzt: $(STORE) src/dbt.c src/zz_fast.c src/zzt.c tests/test_zzt.c | build
	$(CC) $(CFLAGS) $(INC) $^ -lm -o $@

build/test_adse: $(ADSE) tests/test_adse.c | build
	$(CC) $(CFLAGS) $(INC) $^ -lm -o $@

build/test_hotindex: $(ADSE) tests/test_hotindex.c | build
	$(CC) $(CFLAGS) $(INC) $^ -lm -o $@

build/bench_hotindex: $(ADSE) bench/bench_hotindex.c | build
	$(CC) $(CFLAGS) $(INC) $^ -lm -o $@

build/bench_adse: $(ADSE) src/zzt.c bench/bench_adse.c | build
	$(CC) $(CFLAGS) $(INC) $^ -lm -o $@

build/test_adse_mt: $(ADSE) src/adse_mt.c tests/test_adse_mt.c | build
	$(CC) $(CFLAGS) -pthread $(INC) $^ -lm -o $@

build/bench_adse_mt: $(ADSE) src/adse_mt.c bench/bench_adse_mt.c | build
	$(CC) $(CFLAGS) -pthread $(INC) $^ -lm -o $@

build/oracle_solver: tools/oracle_solver.c | build
	$(CC) $(CFLAGS) $(INC) $^ -lm -o $@

build/test_crash: $(STORE) src/szz.c tests/test_crash.c | build
	$(CC) $(CFLAGS) $(INC) $^ -lm -o $@

build/test_crash_szx: $(STORE) src/szx.c tests/test_crash_szx.c | build
	$(CC) $(CFLAGS) $(INC) $^ -lm -o $@

build/bench_lookup: src/zipzip.c src/splay.c src/btree.c src/bzz.c bench/bench_lookup.c | build
	$(CC) $(CFLAGS) $(INC) $^ -lm -o $@

build/bench_concurrent: src/zipzip.c src/splay.c src/btree.c src/bzz.c bench/bench_concurrent.c | build
	$(CC) $(CFLAGS) -pthread $(INC) $^ -lm -o $@

build/sim_tier: src/bzz.c bench/sim_tier.c | build
	$(CC) $(CFLAGS) $(INC) $^ -lm -o $@

build/bench_real: $(STORE) src/szz.c src/szx.c src/dbt.c bench/bench_real.c | build
	$(CC) $(CFLAGS) $(INC) $^ -lm -o $@

build/bench_real_trackA: $(STORE) src/szz.c src/szx.c src/dbt.c src/zz_fast.c src/zzt.c bench/bench_real_trackA.c | build
	$(CC) $(CFLAGS) $(INC) $^ -lm -o $@

build/bench_cdb: $(STORE) src/dbt.c src/sha256.c src/cbt.c src/cdb.c bench/bench_cdb.c | build
	$(CC) $(CFLAGS) $(INC) $^ -lm -o $@

build/bench_trackA: $(MEM) bench/bench_trackA.c | build
	$(CC) $(CFLAGS) $(INC) $^ -lm -o $@

build/bench_paper2_ablation: $(MEM) bench/bench_paper2_ablation.c | build
	$(CC) $(CFLAGS) $(INC) $^ -lm -o $@

build/bench_concurrent_trackA: src/zz_fast.c src/art.c src/splay.c bench/bench_concurrent_trackA.c | build
	$(CC) $(CFLAGS) -pthread $(INC) $^ -lm -o $@

build/trace_conv: tools/trace_conv.c | build
	$(CC) $(CFLAGS) $(INC) $^ -o $@

test: $(TESTS)
	./build/test_zipzip
	./build/test_zz_fast_art
	./build/test_nstore
	./build/test_dbt
	./build/test_szz
	./build/test_szx
	./build/test_cbt
	./build/test_cdb
	./build/test_canonical 10000
	./build/test_zzt

clean:
	rm -rf build

.PHONY: all test clean
