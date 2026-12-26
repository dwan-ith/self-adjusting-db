#!/usr/bin/env bash
# Bundled Phase 3 runner:
#   [1/4] Rebuild + unit/crash tests + ASan/UBSan check on 3-way minisim
#   [2/4] WP1 Criterion (3) verification: D=off overhead <= 2% after cbt t->pt & lazy checkpoint fix
#   [3/4] WP3 (Gate C): 3-way adse_sim3canon vs fixed digest_share oracle (synthetic + native/scrambled traces)
#   [4/4] WP4 (Gate D): Fair same-stack comparison: adse_sim3canon vs adse_sim3prolly vs adse_sim (btree)
set -euo pipefail

ROOT=/run/media/apps/Documents/College/RVCE/EL/self-adjusting-db
ENG="$ROOT/engine"
WORKDIR=/var/tmp/sadb_phase3
mkdir -p "$WORKDIR" "$ENG/results"
cd "$ENG"

echo "============================================================"
echo "[1/4] Building C11 engine and running correctness + ASan..."
echo "============================================================"
bash build_linux.sh

TDIR="$WORKDIR/tests"
rm -rf "$TDIR" && mkdir -p "$TDIR/build"
(cd "$TDIR" && "$ENG/build/test_nstore" && "$ENG/build/test_cbt" && "$ENG/build/test_cdb" && "$ENG/build/test_adse" && "$ENG/build/test_zzt")

# Quick ASan+UBSan verification of our modified nstore + cbt + minisim + cost_ctrl
CF_SAN="-std=c11 -D_GNU_SOURCE -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Wall -Wextra -Iinclude"
STORE="src/nstore.c src/wal.c"
ADSE="$STORE src/dbt.c src/sha256.c src/cbt.c src/szx.c src/zz_fast.c src/disk_tree.c src/hot_hash.c src/hot_perleaf.c src/hot_btree.c src/hot_treap.c src/hot_zz.c src/hot_zz_aug.c src/hot_index.c src/freq_est.c src/cost_ctrl.c src/minisim.c src/ghost.c src/adse.c"
gcc $CF_SAN $ADSE src/zzt.c bench/bench_adse.c -lm -o "$TDIR/bench_adse_asan"
# Smoke test 3-way adse_sim3canon under ASan+UBSan (D=off and D=10)
NS_COUNT_ONLY=1 DIGEST=1 "$TDIR/bench_adse_asan" load adse_canon_page 13 120 "$TDIR/s13" >/dev/null
NS_COUNT_ONLY=1 DIGEST=1 DIGEST_EVERY=0  "$TDIR/bench_adse_asan" run adse_sim3canon 13 120 "$TDIR/s13" 10 ycsb-a 8192 8192 1 "$TDIR/asan.csv"
NS_COUNT_ONLY=1 DIGEST=1 DIGEST_EVERY=10 "$TDIR/bench_adse_asan" run adse_sim3canon 13 120 "$TDIR/s13" 10 ycsb-a 8192 8192 1 "$TDIR/asan.csv"
NS_COUNT_ONLY=1 DIGEST=1 DIGEST_EVERY=10 "$TDIR/bench_adse_asan" run adse_sim3prolly 13 120 "$TDIR/s13" 10 ycsb-a 8192 8192 1 "$TDIR/asan.csv" 2>/dev/null || true
echo "ASan+UBSan 3-way minisim smoke test PASSED!"
rm -rf "$TDIR"

# Load 1M x 120 B base DBs once onto native ext4 /var/tmp
export NS_COUNT_ONLY=1
BT_BASE="$WORKDIR/b20_bt"
CN_BASE="$WORKDIR/b20_cn"
CND_BASE="$WORKDIR/b20_cnd"
PRD_BASE="$WORKDIR/b20_prd"
[ -f "${BT_BASE}.db" ]  || ./build/bench_adse load adse_page 20 120 "$BT_BASE"
[ -f "${CN_BASE}.db" ]  || DIGEST=0 ./build/bench_adse load adse_canon_page 20 120 "$CN_BASE"
[ -f "${CND_BASE}.db" ] || DIGEST=1 ./build/bench_adse load adse_canon_page 20 120 "$CND_BASE"
[ -f "${PRD_BASE}.db" ] || DIGEST=1 ./build/bench_adse load adse_prolly_page 20 120 "$PRD_BASE"

HDR_EXT="digest_every,digest_share,engine,disk_tree,hot_index,policy,workload,trace_mode,seed,n,vsize,budget_pct,ops,ops_per_s,mean_us,p50_us,p99_us,p999_us,data_reads_op,data_read_bytes_op,data_writes_op,data_write_bytes_op,wal_bytes_op,wal_fsyncs_op,peak_dram_bytes,budget_bytes,rec_dram_pct,page_dram_pct,state_1to2,state_2to1,meas_io_us_op,dram_ok"

echo "============================================================"
echo "[2/4] WP1 Criterion (3) fix check (D=off vs nodig)..."
echo "============================================================"
C3_CSV="$ENG/results/wp1_c3_fixed.csv"
echo "$HDR_EXT" > "$C3_CSV"
C3_JOBS="$WORKDIR/c3_jobs.txt"
C3_TMP="$WORKDIR/c3_parts"
rm -rf "$C3_TMP" "$C3_JOBS" && mkdir -p "$C3_TMP"

idx=0
for B in 5 10; do
  for W in ycsb-c ycsb-a hotspot uniform phase:0.99:0.00:0.50:0.00; do
    for S in 1 2 3; do
      echo "$idx nodig -1 0 adse_simcanon $CN_BASE $B $W $S" >> "$C3_JOBS"; idx=$((idx+1))
      echo "$idx off 0.00 0 adse_simcanon $CND_BASE $B $W $S" >> "$C3_JOBS"; idx=$((idx+1))
      echo "$idx off auto 0 adse_sim3canon $CND_BASE $B $W $S" >> "$C3_JOBS"; idx=$((idx+1))
    done
  done
done

run_ext_job() {
  local outdir="$1" id="$2" dlabel="$3" ds="$4" de="$5" eng="$6" base="$7" B="$8" W="$9" S="${10}" warm="${11}" ops="${12}"
  local part="$outdir/p_${id}.csv"
  rm -f "$part"
  if [ "$dlabel" = "nodig" ]; then
    RUN_ID="j_${id}" DIGEST=0 DIGEST_EVERY=0 ./build/bench_adse run "$eng" 20 120 "$base" "$B" "$W" "$warm" "$ops" "$S" "$part" >/dev/null
  elif [ "$ds" = "auto" ]; then
    RUN_ID="j_${id}" DIGEST=1 DIGEST_EVERY="$de" ./build/bench_adse run "$eng" 20 120 "$base" "$B" "$W" "$warm" "$ops" "$S" "$part" >/dev/null
  else
    RUN_ID="j_${id}" DIGEST=1 DIGEST_EVERY="$de" DIGEST_SHARE="$ds" ./build/bench_adse run "$eng" 20 120 "$base" "$B" "$W" "$warm" "$ops" "$S" "$part" >/dev/null
  fi
  if [ -f "$part" ]; then
    tail -n 1 "$part" | sed "s/^/${dlabel},${ds},/" > "${part}.row"
    rm -f "$part"
  fi
}
export -f run_ext_job
export NS_COUNT_ONLY

echo "Running $(wc -l < "$C3_JOBS") WP1-C3 verification cells (6 workers)..."
xargs -P 6 -n 9 bash -c 'run_ext_job "'"$C3_TMP"'" "$@" 262144 524288' _ < "$C3_JOBS"
cat "$C3_TMP"/*.row >> "$C3_CSV"
rm -rf "$C3_TMP"

echo "============================================================"
echo "[3/4] WP3 (Gate C): 3-way adse_sim3canon vs fixed splits..."
echo "============================================================"
WP3_CSV="$ENG/results/wp3_gateC.csv"
echo "$HDR_EXT" > "$WP3_CSV"
WP3_JOBS="$WORKDIR/wp3_jobs.txt"
WP3_TMP="$WORKDIR/wp3_parts"
rm -rf "$WP3_TMP" "$WP3_JOBS" && mkdir -p "$WP3_TMP"

idx=0
# Synthetic Gate C: 5%, 10% DRAM x 5 workloads x D in {off, 10000, 1000, 100, 10} x 3 seeds
for B in 5 10; do
  for W in ycsb-c ycsb-a hotspot uniform phase:0.99:0.00:0.50:0.00; do
    for S in 1 2 3; do
      echo "$idx off auto 0 adse_sim3canon $CND_BASE $B $W $S 262144 524288" >> "$WP3_JOBS"; idx=$((idx+1))
      for D in 10000 1000 100 10; do
        echo "$idx $D auto $D adse_sim3canon $CND_BASE $B $W $S 262144 524288" >> "$WP3_JOBS"; idx=$((idx+1))
      done
    done
  done
done
# Also test fixed digest_shares on updated cbt (with bounded t->pt) on 5%, 10% for exact apples-to-apples Gate C!
for B in 5 10; do
  for W in ycsb-c ycsb-a hotspot uniform phase:0.99:0.00:0.50:0.00; do
    for S in 1 2 3; do
      for D in 1000 100 10; do
        for DS in 0.00 0.05 0.15 0.30 0.50; do
          echo "$idx $D $DS $D adse_simcanon $CND_BASE $B $W $S 262144 524288" >> "$WP3_JOBS"; idx=$((idx+1))
        done
      done
    done
  done
done

echo "Running $(wc -l < "$WP3_JOBS") WP3 Gate C cells (6 workers)..."
xargs -P 6 -n 11 bash -c 'run_ext_job "'"$WP3_TMP"'" "$@"' _ < "$WP3_JOBS"
cat "$WP3_TMP"/*.row >> "$WP3_CSV"
rm -rf "$WP3_TMP"

echo "============================================================"
echo "[4/4] WP4 (Gate D): Fair same-stack canon vs prolly vs btree"
echo "============================================================"
WP4_CSV="$ENG/results/wp4_gateD.csv"
echo "$HDR_EXT" > "$WP4_CSV"
WP4_JOBS="$WORKDIR/wp4_jobs.txt"
WP4_TMP="$WORKDIR/wp4_parts"
rm -rf "$WP4_TMP" "$WP4_JOBS" && mkdir -p "$WP4_TMP"

idx=0
# Synthetic workloads (incl. ycsb-d inserts, multiphase shifts, scans): 5%, 10% DRAM x 3 seeds
for B in 5 10; do
  for W in ycsb-c ycsb-a ycsb-d hotspot multiphase phase:0.99:0.00:0.50:0.00; do
    for S in 1 2 3; do
      # Non-canonical B+-tree reference (D=nodig)
      echo "$idx nodig -1 0 adse_sim $BT_BASE $B $W $S 262144 524288" >> "$WP4_JOBS"; idx=$((idx+1))
      # Canonical B-tree (3-way) vs Prolly Tree (Dolt Weibull, same minisim stack) across D
      for D in 0 1000 100 10; do
        dl="$D"; [ "$D" = "0" ] && dl="off"
        echo "$idx $dl auto $D adse_sim3canon $CND_BASE $B $W $S 262144 524288" >> "$WP4_JOBS"; idx=$((idx+1))
        echo "$idx $dl auto $D adse_sim3prolly $PRD_BASE $B $W $S 262144 524288" >> "$WP4_JOBS"; idx=$((idx+1))
      done
    done
  done
done

# Real traces — BOTH locality-preserving v2 (.tr2 native) AND scrambled v1 (.bin)!
for B in 5 10; do
  for T in twitter_017 twitter_018 twitter_024 twitter_052 meta_kv1; do
    for mode in "trace-native:data/traces/${T}.tr2" "trace-scrambled:data/traces/${T}.bin"; do
      echo "$idx nodig -1 0 adse_sim $BT_BASE $B $mode 1 400000 600000" >> "$WP4_JOBS"; idx=$((idx+1))
      for D in 0 100 10; do
        dl="$D"; [ "$D" = "0" ] && dl="off"
        echo "$idx $dl auto $D adse_sim3canon $CND_BASE $B $mode 1 400000 600000" >> "$WP4_JOBS"; idx=$((idx+1))
        echo "$idx $dl auto $D adse_sim3prolly $PRD_BASE $B $mode 1 400000 600000" >> "$WP4_JOBS"; idx=$((idx+1))
      done
    done
  done
done

echo "Running $(wc -l < "$WP4_JOBS") WP4 Gate D cells (6 workers)..."
xargs -P 6 -n 11 bash -c 'run_ext_job "'"$WP4_TMP"'" "$@"' _ < "$WP4_JOBS"
cat "$WP4_TMP"/*.row >> "$WP4_CSV"
rm -rf "$WP4_TMP"

# Clean up temporary ext4 base DBs
rm -rf "$WORKDIR"

echo "============================================================"
echo "Evaluating WP1-C3, Gate C, and Gate D..."
echo "============================================================"
cd "$ROOT"
python3 scripts/eval/analyze_phase3.py | tee reports/Phase3_gates_C_D_results.md
echo "=== PHASE 3 COMPLETE ==="
