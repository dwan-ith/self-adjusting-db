#!/usr/bin/env bash
# Held-out comparison of record/page split policies at 1M x 120 B (exact I/O counts, OS cache).
# The controller was tuned on seed 1 and on twitter_018 / twitter_052, all at 5%, and frozen
# before this grid ran; those two traces at 5% are therefore not held out.
# The other trace cells at 5% were seen on an earlier build (p1_development_grid.csv).
# Budgets below about 4% are infeasible at this record size: the page table and pinned
# inner nodes alone exceed them.
# Resumable: finished cells are skipped. Stops if the disk drops below 10 GB free.
cd "$(dirname "$0")/.." || exit 1
export NS_COUNT_ONLY=1
OUT=results/p1_heldout.csv; B=data/p1/b20; X=build/bench_adse; [ -f $X.exe ] && X=$X.exe
[ -f $B.db ] || { mkdir -p data/p1; ./$X load adse_page 20 120 $B; }
run() { # engine budget workload warm ops seed
    grep -q "^$1,.*,$3,[a-z]*,$6,1048576,120,$2\.00," $OUT 2>/dev/null && return
    [ "$(df -k . | awk 'NR==2{print int($4/1048576)}')" -lt 10 ] && { echo "low disk, stopping"; exit 2; }
    timeout 600 ./$X run $1 20 120 $B $2 $3 $4 $5 $6 $OUT || echo "FAILED $*"
}
E="adse_page adse_rec adse_5050 adse_kappa adse_cost adse_ghost adse_ackey adse_sim zzt"
synth() { # budget seed
    for w in ycsb-a ycsb-c ycsb-d hotspot uniform phase:0.99:0.50:0.00:0.00 phase:0.99:1.00:0.00:0.00 multiphase; do
        for e in $E; do run $e $1 $w 1048576 1048576 $2; done
    done
}
traces() { # budget
    for t in twitter_017 twitter_018 twitter_024 twitter_045 twitter_052 meta_kv1; do
        for e in $E; do run $e $1 trace-scrambled:data/traces/$t.bin 400000 600000 1; done
    done
}
synth 5 3; traces 5; synth 20 3; traces 20; synth 10 3; traces 10
echo DONE
