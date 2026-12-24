#!/usr/bin/env bash
# Real-trace replay: Twitter twemcache samples (2020Mar) and the Meta CacheLib
# kvcache trace (first 1 GB of kvcache_traces_1.csv), converted with
# tools/trace_conv. Each trace is replayed against the 2^20-record databases:
# the first third warms the cache, the rest is measured (Meta: 3M + 6M requests).
# Resumable: (engine, trace, budget) triples already in $OUT are skipped.
set -e
cd "$(dirname "$0")/.."
OUT=${OUT:-results/real_traces.csv}
T=data/traces
done_run() { [ -f "$OUT" ] && grep -q "^$1,$2,$3\.0," "$OUT"; }
for pct in ${BUDGETS:-2 5}; do
  for tr in twitter_017 twitter_024 twitter_052 meta_kv1; do
    if [ "$tr" = meta_kv1 ]; then WARM=3000000; OPS=6000000; else WARM=333333; OPS=666667; fi
    w="trace:$T/$tr.bin"; name="$tr.bin"
    done_run szz "$name" $pct     || ./build/bench_real.exe run szz     20 120 data/L20_szz     $pct "$w" $WARM $OPS $OUT 0.9
    done_run btree "$name" $pct   || ./build/bench_real.exe run btree   20 120 data/L20_btree   $pct "$w" $WARM $OPS $OUT
    done_run twotree "$name" $pct || ./build/bench_real.exe run twotree 20 120 data/L20_twotree $pct "$w" $WARM $OPS $OUT 0.5 0.1
  done
done
