#!/usr/bin/env bash
# Self-contained runner for Phase 0 (WP0 verification), Phase 1 (WP1 Gate A),
# and Phase 2 (frozen Paper 1 held-out suite + zzt gap diagnostic).
# All temporary DBs run on native Linux ext4 (/var/tmp) to avoid ntfs3 distortion.
set -e
ROOT=/run/media/apps/Documents/College/RVCE/EL/self-adjusting-db
ENG="$ROOT/engine"
WORK=/var/tmp/sadb_phase012
mkdir -p "$WORK/p1" "$WORK/wp1" "$WORK/jobs" "$WORK/tests/build"

echo "================================================================"
echo "PHASE 0 (WP0): Rebuild, remaining test_szx, sanitizers, DRAM check"
echo "================================================================"
cd "$ENG"
bash build_linux.sh

if [ "${SKIP_TESTS:-0}" != "1" ]; then
# Re-verify modified modules (nstore, cbt, adse, zzt) under release & ASan/UBSan
cd "$WORK/tests"
"$ENG/build/test_nstore"
"$ENG/build/test_cbt"
"$ENG/build/test_zzt"
"$ENG/build/test_adse"
"$ENG/build/test_adse_mt"

cd "$ENG"
CF_SAN="-std=c11 -D_GNU_SOURCE -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Wall -Wextra -Iinclude"
STORE="src/nstore.c src/wal.c"
ADSE="$STORE src/dbt.c src/sha256.c src/cbt.c src/szx.c src/zz_fast.c src/disk_tree.c src/hot_hash.c src/hot_perleaf.c src/hot_btree.c src/hot_treap.c src/hot_zz.c src/hot_zz_aug.c src/hot_index.c src/freq_est.c src/cost_ctrl.c src/minisim.c src/ghost.c src/adse.c"
gcc $CF_SAN $ADSE tests/test_adse.c -lm -o "$WORK/tests/test_adse_asan" &
gcc $CF_SAN $STORE src/dbt.c src/zz_fast.c src/zzt.c tests/test_zzt.c -lm -o "$WORK/tests/test_zzt_asan" &
gcc $CF_SAN $STORE src/sha256.c tests/test_cbt.c -lm -o "$WORK/tests/test_cbt_asan" &
wait
cd "$WORK/tests"
./test_cbt_asan
./test_zzt_asan
./test_adse_asan
fi

# Verify WP0 DRAM budget fix on ycsb-d (1M x 120B, 5% DRAM, seed 3)
echo "--- WP0 DRAM overshoot verification (ycsb-d at 5% DRAM) ---"
export NS_COUNT_ONLY=1
B20="$WORK/p1/b20"
[ -f "$B20.db" ] || "$ENG/build/bench_adse" load adse_page 20 120 "$B20"
WP0_CSV="$WORK/wp0_dram_check.csv"
rm -f "$WP0_CSV"
for e in adse_rec adse_5050 adse_kappa adse_sim zzt; do
  RUN_ID="wp0_$e" "$ENG/build/bench_adse" run "$e" 20 120 "$B20" 5 ycsb-d 1048576 1048576 3 "$WP0_CSV"
done
python3 - "$WP0_CSV" <<'PY'
import csv, sys
bad = 0
with open(sys.argv[1]) as f:
    for r in csv.DictReader(f):
        ratio = float(r["peak_dram_bytes"]) / float(r["budget_bytes"])
        ok = ratio <= 1.01
        if not ok: bad += 1
        print(f"  WP0 CHECK {r['engine']:<12}: dram/budget = {ratio:.4f} ({'PASS' if ok else 'FAIL'})")
if bad:
    sys.exit("WP0 DRAM budget check FAILED!")
print("WP0 DRAM budget check PASSED (all <= 1.01x budget)!")
PY

echo "================================================================"
echo "PHASE 1 (WP1 / GATE A): 3-Way Split (Pages / Records / Digests)"
echo "================================================================"
C20_DIG="$WORK/wp1/c20_dig"
C20_NODIG="$WORK/wp1/c20_nodig"
[ -f "$C20_DIG.db" ]   || DIGEST=1 "$ENG/build/bench_adse" load adse_simcanon 20 120 "$C20_DIG"
[ -f "$C20_NODIG.db" ] || DIGEST=0 "$ENG/build/bench_adse" load adse_simcanon 20 120 "$C20_NODIG"

WP1_OUT="$ENG/results/wp1_gate_a.csv"
WP1_JOBS="$WORK/jobs/wp1_jobs.txt"
rm -f "$WP1_JOBS"
mkdir -p "$WORK/wp1_parts"
# Merge any previously finished partial CSVs from interrupted run
for p in "$WORK/wp1_parts"/p_*.csv; do
  [ -f "$p" ] || continue
  if [ ! -f "$WP1_OUT" ]; then cat "$p" > "$WP1_OUT"; else tail -n +2 "$p" >> "$WP1_OUT"; fi
  rm -f "$p"
done

# 1M records, budgets {4%, 5%, 10%}, 5 workloads (incl. scan-heavy), D in {0, 10000, 1000, 100, 10}, ds in {0, 5, 15, 30, 50}, 3 seeds
# Note: 3% DRAM is below cbt's fixed+pinned metadata at 1M x 120B (~3.8 MB vs 4.02 MB), so we test 4%, 5%, 10% (and include 3% for nodig/D=100 sanity).
WLS="ycsb-c ycsb-a hotspot uniform phase:0.99:0.00:0.50:0.00"
jid=0
for b in 4 5 10; do
  for w in $WLS; do
    for s in 1 2 3; do
      # Baseline without digests
      tag="adse_simcanon_nodig"
      if ! grep -q "^${tag},.*,${w},[a-z]*,${s},1048576,120,${b}\.00," "$WP1_OUT" 2>/dev/null; then
        jid=$((jid + 1))
        echo "DIGEST=0 DIGEST_EVERY=0 ENGINE_TAG=${tag} RUN_ID=w${jid} $ENG/build/bench_adse run adse_simcanon 20 120 $C20_NODIG $b $w 500000 500000 $s $WORK/wp1_parts/p_${jid}.csv" >> "$WP1_JOBS"
      fi
      # With digests enabled across D and digest_share
      for D in 0 10000 1000 100 10; do
        for ds in 0 5 15 30 50; do
          tag="adse_simcanon_D${D}_ds${ds}"
          ds_frac=$(python3 -c "print(f'{$ds/100.0:.2f}')")
          if ! grep -q "^${tag},.*,${w},[a-z]*,${s},1048576,120,${b}\.00," "$WP1_OUT" 2>/dev/null; then
            jid=$((jid + 1))
            echo "DIGEST=1 DIGEST_EVERY=${D} DIGEST_SHARE=${ds_frac} ENGINE_TAG=${tag} RUN_ID=w${jid} $ENG/build/bench_adse run adse_simcanon 20 120 $C20_DIG $b $w 500000 500000 $s $WORK/wp1_parts/p_${jid}.csv" >> "$WP1_JOBS"
          fi
        done
      done
    done
  done
done

if [ -f "$WP1_JOBS" ]; then
  echo "Running $(wc -l < "$WP1_JOBS") WP1 Gate A jobs with 6 parallel workers..."
  xargs -P 6 -I{} bash -c 'NS_COUNT_ONLY=1 eval "{}"' < "$WP1_JOBS"
  # Merge per-job CSV parts safely
  for p in "$WORK/wp1_parts"/p_*.csv; do
    [ -f "$p" ] || continue
    if [ ! -f "$WP1_OUT" ]; then
      cat "$p" > "$WP1_OUT"
    else
      tail -n +2 "$p" >> "$WP1_OUT"
    fi
    rm -f "$p"
  done
fi
python3 "$ROOT/scripts/eval/wp1_gate_a.py" "$WP1_OUT"

echo "================================================================"
echo "PHASE 2 (WP2 / GATE B): Frozen Paper 1 Held-Out Suite + zzt Gap"
echo "================================================================"
P1_OUT="$ENG/results/p1_heldout.csv"
# Drop the 2 pre-WP0 over-budget ycsb-d rows (adse_rec and zzt) so they re-run with strict <1% budget
if [ -f "$P1_OUT" ]; then
  python3 - "$P1_OUT" <<'PY'
import csv, sys
p = sys.argv[1]
with open(p, newline="") as f:
    rdr = csv.reader(f)
    hdr = next(rdr)
    idx_e = hdr.index("engine")
    idx_w = hdr.index("workload")
    idx_p = hdr.index("peak_dram_bytes")
    idx_b = hdr.index("budget_bytes")
    kept = []
    dropped = 0
    for row in rdr:
        if row[idx_w] == "ycsb-d" and float(row[idx_p]) > float(row[idx_b]) * 1.01:
            dropped += 1
            continue
        kept.append(row)
if dropped:
    with open(p, "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(hdr)
        w.writerows(kept)
    print(f"Removed {dropped} pre-WP0 over-budget ycsb-d row(s) from {p} for clean re-run.")
PY
fi

P1_JOBS="$WORK/jobs/p1_jobs.txt"
rm -f "$P1_JOBS"
mkdir -p "$WORK/p1_parts"
ENGINES="adse_page adse_rec adse_5050 adse_kappa adse_cost adse_ghost adse_ackey adse_sim zzt"
SYNTH_WLS="ycsb-a ycsb-c ycsb-d hotspot uniform phase:0.99:0.50:0.00:0.00 phase:0.99:1.00:0.00:0.00 multiphase"
TRACES="twitter_017 twitter_018 twitter_024 twitter_045 twitter_052 meta_kv1"

jid=0
for b in 5 20 10; do
  for w in $SYNTH_WLS; do
    for e in $ENGINES; do
      if ! grep -q "^${e},.*,${w},[a-z]*,3,1048576,120,${b}\.00," "$P1_OUT" 2>/dev/null; then
        jid=$((jid + 1))
        echo "RUN_ID=p${jid} $ENG/build/bench_adse run $e 20 120 $B20 $b $w 1048576 1048576 3 $WORK/p1_parts/p_${jid}.csv" >> "$P1_JOBS"
      fi
    done
  done
  for t in $TRACES; do
    w="trace-scrambled:data/traces/${t}.bin"
    for e in $ENGINES; do
      if ! grep -q "^${e},.*,${w},[a-z]*,1,1048576,120,${b}\.00," "$P1_OUT" 2>/dev/null; then
        jid=$((jid + 1))
        echo "cd $ENG && RUN_ID=p${jid} ./build/bench_adse run $e 20 120 $B20 $b $w 400000 600000 1 $WORK/p1_parts/p_${jid}.csv" >> "$P1_JOBS"
      fi
    done
  done
done

if [ -f "$P1_JOBS" ]; then
  echo "Running $(wc -l < "$P1_JOBS") frozen Paper 1 held-out jobs with 6 parallel workers..."
  xargs -P 6 -I{} bash -c 'NS_COUNT_ONLY=1 eval "{}"' < "$P1_JOBS"
  for p in "$WORK/p1_parts"/p_*.csv; do
    [ -f "$p" ] || continue
    if [ ! -f "$P1_OUT" ]; then
      cat "$p" > "$P1_OUT"
    else
      tail -n +2 "$p" >> "$P1_OUT"
    fi
    rm -f "$p"
  done
fi

echo "--- Paper 1 Held-Out Summary (Gate B) ---"
cd "$ROOT"
python3 scripts/eval/p1_heldout.py

echo "--- WP2 zzt Gap Diagnostic (twitter_018 & twitter_052 at 5% DRAM) ---"
cd "$ENG"
for t in twitter_018 twitter_052; do
  echo "=== DIAG $t ==="
  for e in adse_sim adse_rec adse_cost zzt; do
    DIAG=1 NS_COUNT_ONLY=1 RUN_ID="diag_${t}_${e}" ./build/bench_adse run "$e" 20 120 "$B20" 5 "trace-scrambled:data/traces/${t}.bin" 400000 600000 1 /dev/null
  done
done

echo "--- Cleaning temporary DB working files in $WORK ---"
rm -rf "$WORK"
echo "=== PHASE 0 + 1 + 2 COMPLETE ==="
