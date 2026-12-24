#!/usr/bin/env bash
# Build the engine, tests and the real benchmark on Linux (incl. WSL).
# RocksDB is optional: ROCKSDB=/path/to/rocksdb (with librocksdb.a built).
set -e
cd "$(dirname "$0")"
mkdir -p build results data
CF="-std=c11 -D_GNU_SOURCE -O2 -march=native -Wall -Wextra -Iinclude"
gcc $CF src/nstore.c src/wal.c tests/test_nstore.c -o build/test_nstore
gcc $CF src/nstore.c src/wal.c src/dbt.c tests/test_dbt.c -o build/test_dbt
gcc $CF src/nstore.c src/wal.c src/szz.c tests/test_szz.c -lm -o build/test_szz
gcc $CF src/nstore.c src/wal.c src/szz.c tests/test_crash.c -lm -o build/test_crash
gcc $CF tools/trace_conv.c -o build/trace_conv
if [ -n "$ROCKSDB" ]; then
  gcc $CF -DHAVE_ROCKSDB -Ibench -I"$ROCKSDB/include" src/nstore.c src/wal.c src/szz.c src/dbt.c \
      bench/rdb_adapter.c bench/bench_real.c "$ROCKSDB/librocksdb.a" -lstdc++ -lpthread -lrt -ldl -lz -lm -o build/bench_real
else
  gcc $CF src/nstore.c src/wal.c src/szz.c src/dbt.c bench/bench_real.c -lm -o build/bench_real
fi
echo "built (rocksdb: ${ROCKSDB:-no})"
