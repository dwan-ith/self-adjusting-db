#!/usr/bin/env bash
# Factor analysis for the rank = tier question, 2^20 records x 120 B:
#   btree  -> btreep (inner nodes pinned) -> szx (key-only canonical inner
#   levels + per-leaf record tier, fixed share) -> szxp (+ inner levels
#   pinned) -> szxr (one heat-per-byte rank decides residency).
# btree and szx rows come from results/szx_matrix.csv / szx_matrix_k8.csv.
# Resumable: (engine, workload, budget) triples already in $OUT are skipped.
set -e
cd "$(dirname "$0")/.."
OUT=${OUT:-results/factor_matrix.csv}
BIN=${BIN:-./build/bench_real2.exe}
WARM=${WARM:-300000}; OPS=${OPS:-300000}
export SZX_KAPPA=${SZX_KAPPA:-8}
done_run() { [ -f "$OUT" ] && grep -q "^$1,$2,$3\.0," "$OUT"; }
for pct in ${BUDGETS:-2 5 20}; do
  for w in ${WORKLOADS:-ycsb-a ycsb-b ycsb-c ycsb-d ycsb-e ycsb-f hotspot uniform}; do
    done_run btreep $w $pct || $BIN run btreep 20 120 data/L20_btree  $pct $w $WARM $OPS $OUT
    done_run szxp $w $pct   || $BIN run szxp   20 120 data/L20_szx5b $pct $w $WARM $OPS $OUT 0.5
    done_run szxr $w $pct   || $BIN run szxr   20 120 data/L20_szx5b $pct $w $WARM $OPS $OUT 0.5
  done
done
