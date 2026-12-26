#!/usr/bin/env bash
# run_paper_suite.sh — Full Reproducible Q1 Evaluation Driver (Linux NVMe / WSL2)
#
# Modes:
#   ./run_paper_suite.sh fast   # ~10 min smoke/artifact check (lg_n=17, 3 seeds)
#   ./run_paper_suite.sh full   # full camera-ready matrix (lg_n=20..26, 5 seeds)
set -euo pipefail
MODE="${1:-fast}"
cd "$(dirname "$0")/.."

mkdir -p build results data/paper
echo "=== Building ADSE C11 Engine Suite (Release -O3) ==="
CF="-std=c11 -D_GNU_SOURCE -O3 -march=native -Wall -Wextra -Iinclude"
ADSE="src/nstore.c src/wal.c src/dbt.c src/sha256.c src/cbt.c src/szx.c src/zz_fast.c \
      src/disk_tree.c src/hot_hash.c src/hot_perleaf.c src/hot_btree.c src/hot_treap.c \
      src/hot_zz.c src/hot_zz_aug.c src/hot_index.c src/freq_est.c src/cost_ctrl.c src/minisim.c src/ghost.c src/adse.c"

gcc $CF $ADSE src/zzt.c bench/bench_adse.c -lm -o build/bench_adse
gcc $CF $ADSE bench/bench_hotindex.c -lm -o build/bench_hotindex
gcc $CF -pthread $ADSE src/adse_mt.c bench/bench_adse_mt.c -lm -o build/bench_adse_mt
gcc $CF tools/oracle_solver.c -lm -o build/oracle_solver
gcc $CF tools/trace_conv.c -o build/trace_conv

if [ "$MODE" = "fast" ]; then
    LG=17; WARM=25000; OPS=50000; SEEDS=3; BUDGETS="2 5 20"
else
    LG=20; WARM=200000; OPS=400000; SEEDS=5; BUDGETS="1 2 5 10 20"
fi
VS=120

echo "=== Loading Base Images (lg_n=$LG, vsize=$VS) ==="
./build/bench_adse load adse_cost  $LG $VS data/paper/base_btree
./build/bench_adse load adse_canon $LG $VS data/paper/base_canon
./build/bench_adse load adse_szx   $LG $VS data/paper/base_szx

echo "=== RQ1: Policy & Granularity Ablation (Page vs Rec vs 50/50 vs Kappa vs Cost vs Canon) ==="
OUT_RQ1="results/paper_rq1_ablation.csv"
rm -f "$OUT_RQ1"
for B in $BUDGETS; do
  for WL in ycsb-a ycsb-b ycsb-c ycsb-d ycsb-e ycsb-f hotspot uniform; do
    for S in $(seq 1 $SEEDS); do
      for E in adse_page adse_rec adse_5050 adse_kappa adse_cost adse_cost_adapt twotree zzt; do
        ./build/bench_adse run "$E" $LG $VS data/paper/base_btree "$B" "$WL" $WARM $OPS "$S" "$OUT_RQ1"
      done
      ./build/bench_adse run adse_canon $LG $VS data/paper/base_canon "$B" "$WL" $WARM $OPS "$S" "$OUT_RQ1"
      ./build/bench_adse run szxp       $LG $VS data/paper/base_szx   "$B" "$WL" $WARM $OPS "$S" "$OUT_RQ1"
    done
  done
done

echo "=== RQ2: Decisive 7-Way HotIndex Comparison ==="
./build/bench_hotindex $LG $VS 5 $OPS $SEEDS results/paper_rq2_hotindex.csv

echo "=== RQ3: Predictive Phase Diagram Grid (Spatial Clustering sigma x DRAM Budget) ==="
OUT_RQ3="results/paper_rq3_phase.csv"
OUT_ORC="results/paper_rq3_oracle.csv"
rm -f "$OUT_RQ3" "$OUT_ORC"
echo "n,vsize,budget_pct,zipf,sigma,alpha_r,beta_r,scan_frac,write_frac,opt_io_us,page_io_us,rec_io_us,opt_reads,opt_read_bytes,opt_rec_pct,opt_page_pct,pages_rec,pages_page,winner" > "$OUT_ORC"
NKEYS=$((1 << LG))
for B in 2 5 10 20; do
  for SIGMA in 0.00 0.25 0.50 0.75 1.00; do
    ./build/oracle_solver --synthetic $NKEYS $VS "$B" 0.99 "$SIGMA" 30 2000 0.0 0.0 --no-header >> "$OUT_ORC"
    WL="phase:0.99:${SIGMA}:0.00:0.00"
    for S in $(seq 1 $SEEDS); do
      for E in adse_page adse_rec adse_cost; do
        ./build/bench_adse run "$E" $LG $VS data/paper/base_btree "$B" "$WL" $WARM $OPS "$S" "$OUT_RQ3"
      done
    done
  done
done

echo "=== RQ4: 6-Phase Non-Stationary Regime Shift Time-Series ==="
rm -f results/paper_rq4_timeseries.csv results/paper_rq4_summary.csv
for E in adse_page adse_rec adse_kappa adse_cost adse_cost_adapt; do
  TS_CSV=results/paper_rq4_timeseries.csv ./build/bench_adse run "$E" $LG $VS data/paper/base_btree 5 multiphase 10000 120000 1 results/paper_rq4_summary.csv
done

echo "=== RQ5: Multi-Core Scaling (1..12 Threads) ==="
./build/bench_adse_mt $LG $VS 5 $OPS 16 results/paper_rq5_mt.csv

echo "=== Optional RQ6: Microsoft Bf-Tree (if cargo installed) ==="
if command -v cargo >/dev/null 2>&1; then
  ./build/bench_adse dump $LG ycsb-c $WARM $OPS 1 data/paper/ycsb_c_s1.wlb
  (cd bench/bftree_harness && cargo run --release -- ../../data/paper/ycsb_c_s1.wlb $VS 5 ycsb-c 1 ../../results/paper_rq6_bftree.csv)
fi

echo "=== Running Python Audit, Statistical Summary & Figure Generator ==="
if command -v python3 >/dev/null 2>&1; then
  python3 ../scripts/eval/audit_csvs.py results/
  python3 ../scripts/eval/stats_summary.py results/
  python3 ../scripts/eval/plot_figures.py results/ results/figures/
fi
echo "=== PAPER SUITE COMPLETE ==="
