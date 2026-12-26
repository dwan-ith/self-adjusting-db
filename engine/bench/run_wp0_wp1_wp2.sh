#!/usr/bin/env bash
# Unified runner for Phase 0 (WP0 budget verification), Phase 1 (WP1 Gate A),
# and Phase 2 (WP2 frozen held-out Paper 1 grid).
# All temporary DB files live on native ext4 (/var/tmp/sadb_exp) and are cleaned up.
set -euo pipefail

ENG=/run/media/apps/Documents/College/RVCE/EL/self-adjusting-db/engine
WORKDIR=/var/tmp/sadb_exp
mkdir -p "$WORKDIR" "$ENG/results"
cd "$ENG"

echo "============================================================"
echo "[1/4] Rebuilding C11 suite and running WP0 verification..."
echo "============================================================"
bash build_linux.sh

TDIR="$WORKDIR/tests"
rm -rf "$TDIR" && mkdir -p "$TDIR/build"
(cd "$TDIR" && "$ENG/build/test_nstore" && "$ENG/build/test_cbt" && "$ENG/build/test_zzt" && "$ENG/build/test_adse")
rm -rf "$TDIR"

# Load 1M x 120 B base DBs once onto native ext4 /var/tmp
export NS_COUNT_ONLY=1
BT_BASE="$WORKDIR/b20_bt"
CN_BASE="$WORKDIR/b20_cn"
CND_BASE="$WORKDIR/b20_cnd"
[ -f "${BT_BASE}.db" ]  || ./build/bench_adse load adse_page 20 120 "$BT_BASE"
[ -f "${CN_BASE}.db" ]  || DIGEST=0 ./build/bench_adse load adse_canon_page 20 120 "$CN_BASE"
[ -f "${CND_BASE}.db" ] || DIGEST=1 ./build/bench_adse load adse_canon_page 20 120 "$CND_BASE"

echo "============================================================"
echo "[2/4] WP0: Verify <1% DRAM overshoot on ycsb-d (5% DRAM)..."
echo "============================================================"
WP0_CSV="$ENG/results/wp0_budget_check.csv"
rm -f "$WP0_CSV"
for e in adse_page adse_rec adse_5050 adse_kappa adse_cost adse_ghost adse_ackey adse_sim zzt; do
  ./build/bench_adse run "$e" 20 120 "$BT_BASE" 5 ycsb-d 1048576 1048576 3 "$WP0_CSV"
done
python3 - "$WP0_CSV" <<'PY'
import csv, sys
with open(sys.argv[1]) as f:
    for r in csv.DictReader(f):
        pct = 100.0 * float(r["peak_dram_bytes"]) / float(r["budget_bytes"])
        print(f"  WP0 {r['engine']:12s}: peak={float(r['peak_dram_bytes'])/1e6:.3f}MB / budget={float(r['budget_bytes'])/1e6:.3f}MB ({pct:.2f}%) rd={float(r['data_reads_op']):.4f}")
PY

echo "============================================================"
echo "[3/4] WP1 (Gate A): 3-way split (Pages vs Records vs Digests)"
echo "============================================================"
WP1_CSV="$ENG/results/wp1_gateA.csv"
WP1_JOBS="$WORKDIR/wp1_jobs.txt"
WP1_TMP="$WORKDIR/wp1_parts"
rm -rf "$WP1_TMP" "$WP1_JOBS"
mkdir -p "$WP1_TMP"

# Resumable helper
if [ ! -f "$WP1_CSV" ]; then
  echo "digest_every,digest_share,engine,disk_tree,hot_index,policy,workload,trace_mode,seed,n,vsize,budget_pct,ops,ops_per_s,mean_us,p50_us,p99_us,p999_us,data_reads_op,data_read_bytes_op,data_writes_op,data_write_bytes_op,wal_bytes_op,wal_fsyncs_op,peak_dram_bytes,budget_bytes,rec_dram_pct,page_dram_pct,state_1to2,state_2to1,meas_io_us_op,dram_ok" > "$WP1_CSV"
fi

# Generate WP1 Gate A job list:
# Budgets: 3, 5, 10 (note: at 3% DRAM, canonical pinned+overhead is checked; 5% & 10% are primary)
# Workloads: ycsb-c, ycsb-a, hotspot, uniform, phase:0.99:0.00:0.50:0.00 (scan-heavy)
# Digest frequencies: off (DIGEST=0 baseline & DIGEST=1,D=0), 10000, 1000, 100, 10
# Digest shares: 0.00, 0.05, 0.15, 0.30, 0.50
# Seeds: 1, 2, 3
idx=0
for B in 3 5 10; do
  for W in ycsb-c ycsb-a hotspot uniform phase:0.99:0.00:0.50:0.00; do
    for S in 1 2 3; do
      # Baseline without digests (D=nodig, ds=-1)
      if ! grep -q "^nodig,-1,adse_simcanon,.*,$W,synthetic,$S,1048576,120,${B}\.00," "$WP1_CSV" 2>/dev/null; then
        echo "$idx nodig -1 0 $CN_BASE $B $W $S" >> "$WP1_JOBS"
        idx=$((idx + 1))
      fi
      # Digests enabled, D=off (never call cbt_root during run), ds=0.00
      if ! grep -q "^off,0.00,adse_simcanon,.*,$W,synthetic,$S,1048576,120,${B}\.00," "$WP1_CSV" 2>/dev/null; then
        echo "$idx off 0.00 0 $CND_BASE $B $W $S" >> "$WP1_JOBS"
        idx=$((idx + 1))
      fi
      # Active digest frequencies x digest shares
      for D in 10000 1000 100 10; do
        for DS in 0.00 0.05 0.15 0.30 0.50; do
          if ! grep -q "^${D},${DS},adse_simcanon,.*,$W,synthetic,$S,1048576,120,${B}\.00," "$WP1_CSV" 2>/dev/null; then
            echo "$idx $D $DS $D $CND_BASE $B $W $S" >> "$WP1_JOBS"
            idx=$((idx + 1))
          fi
        done
      done
    done
  done
done

if [ -s "$WP1_JOBS" ]; then
  echo "Running $(wc -l < "$WP1_JOBS") WP1 Gate A cells with 6 parallel workers (NS_COUNT_ONLY=1)..."
  run_wp1_job() {
    local id="$1" dlabel="$2" ds="$3" de="$4" base="$5" B="$6" W="$7" S="$8"
    local part="$WP1_TMP/p_${id}.csv"
    rm -f "$part"
    if [ "$dlabel" = "nodig" ]; then
      RUN_ID="wp1_${id}" DIGEST=0 DIGEST_EVERY=0 ./build/bench_adse run adse_simcanon 20 120 "$base" "$B" "$W" 262144 524288 "$S" "$part" >/dev/null
    elif [ "$dlabel" = "off" ]; then
      RUN_ID="wp1_${id}" DIGEST=1 DIGEST_EVERY=0 DIGEST_SHARE="$ds" ./build/bench_adse run adse_simcanon 20 120 "$base" "$B" "$W" 262144 524288 "$S" "$part" >/dev/null
    else
      RUN_ID="wp1_${id}" DIGEST=1 DIGEST_EVERY="$de" DIGEST_SHARE="$ds" ./build/bench_adse run adse_simcanon 20 120 "$base" "$B" "$W" 262144 524288 "$S" "$part" >/dev/null
    fi
    if [ -f "$part" ]; then
      tail -n 1 "$part" | sed "s/^/${dlabel},${ds},/" > "${part}.row"
      rm -f "$part"
    fi
  }
  export -f run_wp1_job
  export WP1_TMP NS_COUNT_ONLY
  xargs -P 6 -n 8 bash -c 'run_wp1_job "$@"' _ < "$WP1_JOBS"
  cat "$WP1_TMP"/*.row >> "$WP1_CSV" 2>/dev/null || true
  rm -rf "$WP1_TMP"
fi
echo "WP1 Gate A total rows: $(($(wc -l < "$WP1_CSV") - 1))"

echo "============================================================"
echo "[4/4] Phase 2 (WP2): Finish frozen Paper 1 held-out suite..."
echo "============================================================"
# Remove old over-budget ycsb-d rows for adse_rec and zzt so they are cleanly rerun with WP0 fix
P1_CSV="$ENG/results/p1_heldout.csv"
if [ -f "$P1_CSV" ]; then
  python3 - "$P1_CSV" <<'PY'
import sys
p = sys.argv[1]
with open(p) as f:
    lines = f.readlines()
kept = [lines[0]]
dropped = 0
for ln in lines[1:]:
    if (ln.startswith("adse_rec,") or ln.startswith("zzt,")) and ",ycsb-d," in ln:
        dropped += 1
        continue
    kept.append(ln)
if dropped:
    with open(p, "w") as f:
        f.writelines(kept)
    print(f"Dropped {dropped} legacy over-budget ycsb-d rows for clean WP0 rerun.")
PY
fi

P1_JOBS="$WORKDIR/p1_jobs.txt"
P1_TMP="$WORKDIR/p1_parts"
rm -rf "$P1_TMP" "$P1_JOBS"
mkdir -p "$P1_TMP"

ENGINES="adse_page adse_rec adse_5050 adse_kappa adse_cost adse_ghost adse_ackey adse_sim zzt"
SYNTH="ycsb-a ycsb-c ycsb-d hotspot uniform phase:0.99:0.50:0.00:0.00 phase:0.99:1.00:0.00:0.00 multiphase"
TRACES="twitter_017 twitter_018 twitter_024 twitter_045 twitter_052 meta_kv1"

idx=0
for B in 5 20 10; do
  for W in $SYNTH; do
    for E in $ENGINES; do
      if ! grep -q "^${E},.*,${W},[a-z]*,3,1048576,120,${B}\.00," "$P1_CSV" 2>/dev/null; then
        echo "$idx $E $B $W 1048576 1048576 3" >> "$P1_JOBS"
        idx=$((idx + 1))
      fi
    done
  done
  for T in $TRACES; do
    W="trace-scrambled:data/traces/${T}.bin"
    for E in $ENGINES; do
      if ! grep -q "^${E},.*,${W},[a-z]*,1,1048576,120,${B}\.00," "$P1_CSV" 2>/dev/null; then
        echo "$idx $E $B $W 400000 600000 1" >> "$P1_JOBS"
        idx=$((idx + 1))
      fi
    done
  done
done

if [ -s "$P1_JOBS" ]; then
  echo "Running $(wc -l < "$P1_JOBS") remaining p1_heldout cells with 6 parallel workers..."
  run_p1_job() {
    local id="$1" E="$2" B="$3" W="$4" warm="$5" ops="$6" S="$7"
    local part="$P1_TMP/p_${id}.csv"
    rm -f "$part"
    RUN_ID="p1_${id}" timeout 600 ./build/bench_adse run "$E" 20 120 "$BT_BASE" "$B" "$W" "$warm" "$ops" "$S" "$part" >/dev/null || echo "FAILED $*" >&2
    if [ -f "$part" ]; then
      tail -n 1 "$part" > "${part}.row"
      rm -f "$part"
    fi
  }
  export -f run_p1_job
  export P1_TMP BT_BASE NS_COUNT_ONLY
  xargs -P 6 -n 7 bash -c 'run_p1_job "$@"' _ < "$P1_JOBS"
  cat "$P1_TMP"/*.row >> "$P1_CSV" 2>/dev/null || true
  rm -rf "$P1_TMP"
fi
echo "p1_heldout total rows: $(($(wc -l < "$P1_CSV") - 1))"

# Clean up temporary ext4 base DBs
rm -rf "$WORKDIR"
echo "=== EVALUATING GATE B (p1_heldout.py) ==="
python3 ../scripts/eval/p1_heldout.py || true
echo "=== ALL PHASES 0, 1, 2 COMPLETE ==="
