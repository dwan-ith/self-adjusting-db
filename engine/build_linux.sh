#!/usr/bin/env bash
# Build the full C11 engine, tests, tools, and benchmarks on Linux (incl. WSL).
# RocksDB is optional: ROCKSDB=/path/to/rocksdb (with librocksdb.a built).
set -e
cd "$(dirname "$0")"
mkdir -p build results data
CF="-std=c11 -D_GNU_SOURCE -O2 -march=native -Wall -Wextra -Iinclude"
MEM="src/zipzip.c src/splay.c src/btree.c src/bzz.c src/zz_fast.c src/art.c"
STORE="src/nstore.c src/wal.c"
ADSE="$STORE src/dbt.c src/sha256.c src/cbt.c src/szx.c src/zz_fast.c src/disk_tree.c src/hot_hash.c src/hot_perleaf.c src/hot_btree.c src/hot_treap.c src/hot_zz.c src/hot_zz_aug.c src/hot_index.c src/freq_est.c src/cost_ctrl.c src/minisim.c src/ghost.c src/adse.c"

gcc $CF src/zipzip.c src/splay.c src/btree.c src/bzz.c tests/test_zipzip.c -lm -o build/test_zipzip
gcc $CF src/zz_fast.c src/art.c tests/test_zz_fast_art.c -lm -o build/test_zz_fast_art
gcc $CF $STORE tests/test_nstore.c -o build/test_nstore
gcc $CF $STORE src/dbt.c tests/test_dbt.c -o build/test_dbt
gcc $CF $STORE src/szz.c tests/test_szz.c -lm -o build/test_szz
gcc $CF $STORE src/szx.c tests/test_szx.c -lm -o build/test_szx
gcc $CF $STORE src/sha256.c tests/test_cbt.c -lm -o build/test_cbt
gcc $CF $STORE src/dbt.c src/sha256.c src/cbt.c src/cdb.c tests/test_cdb.c -lm -o build/test_cdb
gcc $CF $STORE src/szx.c tests/test_canonical.c -lm -o build/test_canonical
gcc $CF $STORE src/dbt.c src/zz_fast.c src/zzt.c tests/test_zzt.c -lm -o build/test_zzt
gcc $CF $ADSE tests/test_adse.c -lm -o build/test_adse
gcc $CF $ADSE tests/test_hotindex.c -lm -o build/test_hotindex
gcc $CF -pthread $ADSE src/adse_mt.c tests/test_adse_mt.c -lm -o build/test_adse_mt
gcc $CF $ADSE src/zzt.c bench/bench_adse.c -lm -o build/bench_adse
gcc $CF $ADSE bench/bench_hotindex.c -lm -o build/bench_hotindex
gcc $CF -pthread $ADSE src/adse_mt.c bench/bench_adse_mt.c -lm -o build/bench_adse_mt
gcc $CF tools/oracle_solver.c -lm -o build/oracle_solver
gcc $CF $STORE src/szz.c tests/test_crash.c -lm -o build/test_crash
gcc $CF $STORE src/szx.c tests/test_crash_szx.c -lm -o build/test_crash_szx
gcc $CF tools/trace_conv.c -o build/trace_conv
gcc $CF $MEM bench/bench_trackA.c -lm -o build/bench_trackA
gcc $CF -pthread src/zz_fast.c src/art.c src/splay.c bench/bench_concurrent_trackA.c -lm -o build/bench_concurrent_trackA
gcc $CF $STORE src/dbt.c src/sha256.c src/cbt.c src/cdb.c bench/bench_cdb.c -lm -o build/bench_cdb

if [ -n "$ROCKSDB" ]; then
  gcc $CF -DHAVE_ROCKSDB -Ibench -I"$ROCKSDB/include" $STORE src/szz.c src/szx.c src/dbt.c \
      bench/rdb_adapter.c bench/bench_real.c "$ROCKSDB/librocksdb.a" -lstdc++ -lpthread -lrt -ldl -lz -lm -o build/bench_real
else
  gcc $CF $STORE src/szz.c src/szx.c src/dbt.c bench/bench_real.c -lm -o build/bench_real
fi
gcc $CF $STORE src/szz.c src/szx.c src/dbt.c src/zz_fast.c src/zzt.c bench/bench_real_trackA.c -lm -o build/bench_real_trackA
echo "built full suite (rocksdb: ${ROCKSDB:-no})"
