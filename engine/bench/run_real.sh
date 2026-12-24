#!/usr/bin/env bash
# Full real-system matrix: engines x workloads x DRAM budgets (2^20 records, 120 B values).
# Skips (engine, workload, budget) triples already in $OUT, so it can resume.
# Sequential on purpose: concurrent runs would contend for the same SSD.
set -e
cd "$(dirname "$0")/.."
OUT=${OUT:-results/real_matrix.csv}
WARM=${WARM:-300000}; OPS=${OPS:-300000}
done_run() { [ -f "$OUT" ] && grep -q "^$1,$2,$3\.0," "$OUT"; }
for pct in ${BUDGETS:-2 5 20}; do
  for w in ${WORKLOADS:-ycsb-a ycsb-b ycsb-c ycsb-d ycsb-e ycsb-f hotspot uniform}; do
    done_run szz $w $pct     || ./build/bench_real.exe run szz     20 120 data/L20_szz     $pct $w $WARM $OPS $OUT 0.9
    done_run btree $w $pct   || ./build/bench_real.exe run btree   20 120 data/L20_btree   $pct $w $WARM $OPS $OUT
    done_run twotree $w $pct || ./build/bench_real.exe run twotree 20 120 data/L20_twotree $pct $w $WARM $OPS $OUT 0.5 0.1
  done
done
