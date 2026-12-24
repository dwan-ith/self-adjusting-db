#!/bin/bash
# gate.sh <out.csv> <seeds> <budgets> <shares> <workloads...>   (run from engine/)
# Resumable: configurations already in out.csv are skipped. Stops below 10 GB free.
# Needs data/C20_{canon,prolly_4096,prolly_3000,btree}.db from `bench_cdb load`.
out=$1; seeds=$2; buds=$3; shares=$4; shift 4
export SYNC=${SYNC:-1024} KAPPA=${KAPPA:-4}
trap 'rm -f data/C20_*_run.db data/C20_*_run.wal' EXIT
for s in $seeds; do for b in $buds; do for w in "$@"; do for sh in $shares; do for t in ${TREES:-canon prolly:4096 prolly:3000 btree}; do
  grep -q "^$t,$w,$b,$sh,$KAPPA,$s," "$out" 2>/dev/null && continue
  free=$(df -BG --output=avail . | tail -1 | tr -dc 0-9); [ "$free" -lt 10 ] && { echo "LOW DISK $free GB, stopping"; exit 1; }
  SEED=$s SHARE=$sh timeout 900 ./build/bench_cdb.exe run $t 20 120 data/C20_${t/:/_} $b $w 200000 200000 "$out" || echo "FAILED $t $w $b $sh"
done; done; done; done; done
echo GATE DONE
