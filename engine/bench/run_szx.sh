#!/usr/bin/env bash
# Matrix for the redesigned engine (szx: key-only inner levels, frontier
# record tier, density-aware admission) vs the disk B+-tree and 2-Tree, all
# on the same node store, log and checkpoints. 2^20 records x 120 B values.
# Resumable: (engine, workload, budget) triples already in $OUT are skipped.
set -e
cd "$(dirname "$0")/.."
OUT=${OUT:-results/szx_matrix.csv}
WARM=${WARM:-300000}; OPS=${OPS:-300000}
done_run() { [ -f "$OUT" ] && grep -q "^$1,$2,$3\.0," "$OUT"; }
for pct in ${BUDGETS:-2 5 20}; do
  for w in ${WORKLOADS:-ycsb-a ycsb-b ycsb-c ycsb-d ycsb-e ycsb-f hotspot uniform}; do
    done_run szx $w $pct     || ./build/bench_real.exe run szx     20 120 data/L20_szx5    $pct $w $WARM $OPS $OUT 0.5
    done_run btree $w $pct   || ./build/bench_real.exe run btree   20 120 data/L20_btree   $pct $w $WARM $OPS $OUT
    done_run twotree $w $pct || ./build/bench_real.exe run twotree 20 120 data/L20_twotree $pct $w $WARM $OPS $OUT 0.5 0.1
  done
done
