#!/usr/bin/env python3
"""Analyze WP1 Gate A (3-way Pages / Records / Sidecar Digests split) results."""
import csv
import sys
from collections import defaultdict

PATH = sys.argv[1] if len(sys.argv) > 1 else "engine/results/wp1_gate_a.csv"

# engine tag format: adse_simcanon_D<D>_ds<pct>  or  adse_simcanon_nodig
rows = []
with open(PATH, newline="") as f:
    for r in csv.DictReader(f):
        tag = r["engine"]
        wl = r["workload"]
        bpct = float(r["budget_pct"])
        rd = float(r["data_reads_op"])
        wr = float(r["data_writes_op"])
        rb = float(r["data_read_bytes_op"])
        wb = float(r["data_write_bytes_op"])
        tot_io = rd + wr
        tot_bytes = rb + wb
        dram_ratio = float(r["peak_dram_bytes"]) / float(r["budget_bytes"])
        rows.append((tag, wl, bpct, rd, wr, tot_io, tot_bytes, dram_ratio))

# Aggregate across seeds
agg = defaultdict(list)
for tag, wl, bpct, rd, wr, tot_io, tot_bytes, dr in rows:
    agg[(bpct, wl, tag)].append((rd, wr, tot_io, tot_bytes, dr))

def mean(xs):
    return sum(xs) / len(xs)

# Parse D and ds
by_cell = defaultdict(dict)  # (bpct, wl, D) -> {ds: (tot_io, rd, wr, tot_bytes, max_dr)}
nodig = {}                   # (bpct, wl) -> tot_io
for (bpct, wl, tag), vals in agg.items():
    m_rd = mean([v[0] for v in vals])
    m_wr = mean([v[1] for v in vals])
    m_io = mean([v[2] for v in vals])
    m_by = mean([v[3] for v in vals])
    mx_dr = max(v[4] for v in vals)
    if tag == "adse_simcanon_nodig":
        nodig[(bpct, wl)] = (m_io, m_rd, m_wr, m_by, mx_dr)
    elif "_D" in tag and "_ds" in tag:
        rest = tag.split("_D", 1)[1]
        d_str, ds_str = rest.split("_ds", 1)
        by_cell[(bpct, wl, int(d_str))][int(ds_str)] = (m_io, m_rd, m_wr, m_by, mx_dr)

print(f"Loaded {len(rows)} rows from {PATH}")
max_dr = max(r[7] for r in rows) if rows else 0.0
print(f"Max peak_dram / budget across all Gate A runs: {max_dr:.4f}")
print()

ds_vals = sorted({ds for d in by_cell.values() for ds in d})
budgets = sorted({k[0] for k in by_cell})
wls = sorted({k[1] for k in by_cell})
ds_freqs = sorted({k[2] for k in by_cell})

print("=== WP1 GATE A TABLE (total physical I/Os per op = reads/op + writes/op) ===")
hdr = f"{'B%':>4} {'workload':<24} {'D':>6} | {'nodig':>7} | " + " ".join(f"ds={d:>2}%" for d in ds_vals) + " | best_ds  gain_vs_ds0  gain_vs_ds50"
print(hdr)
print("-" * len(hdr))

best_ds_set_active = set()
# Also compute worst-case regret of EVERY fixed ds across all active (D>0) cells
active_cells = []
d0_overhead = []

for b in budgets:
    for w in wls:
        nd = nodig.get((b, w), (None,))[0]
        for D in ds_freqs:
            cell = by_cell.get((b, w, D))
            if not cell:
                continue
            best_ds = min(cell, key=lambda d: cell[d][0])
            best_io = cell[best_ds][0]
            ds0_io = cell.get(0, (None,))[0]
            ds50_io = cell.get(50, (None,))[0]
            g0 = (1.0 - best_io / ds0_io) * 100.0 if ds0_io and ds0_io > 0 else 0.0
            g50 = (1.0 - best_io / ds50_io) * 100.0 if ds50_io and ds50_io > 0 else 0.0
            cols = " ".join(f"{cell[d][0]:>6.4f}" if d in cell else "   -  " for d in ds_vals)
            nd_s = f"{nd:>7.4f}" if nd is not None else "   -   "
            print(f"{b:>4.0f} {w:<24} {D:>6} | {nd_s} | {cols} |   {best_ds:>2}%     {g0:>6.1f}%       {g50:>6.1f}%")
            if D == 0 and nd is not None and ds0_io is not None:
                d0_overhead.append((b, w, (ds0_io / nd - 1.0) * 100.0))
            if D > 0:
                best_ds_set_active.add(best_ds)
                active_cells.append((b, w, D, best_ds, best_io, cell))

print("\n=== GATE A CRITERIA CHECK ===")
if best_ds_set_active:
    spread = max(best_ds_set_active) - min(best_ds_set_active)
    print(f"1. Best digest share range across active (D>0) cells: {min(best_ds_set_active)}% .. {max(best_ds_set_active)}% (spread = {spread} pp; target >= 10 pp)")
else:
    spread = 0
    print("1. No active cells found.")

# Criterion 2: for each fixed digest cap d in ds_vals, count cells where best_ds beats fixed d by >= 15%
print("2. Improvement of oracle digest share vs EVERY fixed digest cap (on D>0 cells):")
all_beaten_2cells = True
for fixed_d in ds_vals:
    wins15 = []
    max_gain = 0.0
    for b, w, D, bds, bio, cell in active_cells:
        if fixed_d not in cell or cell[fixed_d][0] <= 0:
            continue
        gain = (1.0 - bio / cell[fixed_d][0]) * 100.0
        if gain > max_gain:
            max_gain = gain
        if gain >= 15.0:
            wins15.append((b, w, D, gain))
    status = "PASS" if len(wins15) >= 2 else "FAIL"
    if len(wins15) < 2:
        all_beaten_2cells = False
    print(f"   vs fixed ds={fixed_d:>2}%: {len(wins15):>2} cells with >=15% I/O cut (max cut {max_gain:5.1f}%) [{status}]")

if d0_overhead:
    max_ov = max(x[2] for x in d0_overhead)
    print(f"3. Max overhead at D=0 (ds=0% vs nodig): {max_ov:+.2f}% (target <= +2.0%)")
else:
    max_ov = 0.0

gate_pass = (spread >= 10) and all_beaten_2cells and (max_ov <= 2.0)
print(f"\n>>> GATE A VERDICT: {'PASS (MERGE PAPERS 1+3 INTO 3-WAY CONTROLLER)' if gate_pass else 'FAIL (KEEP PAPER 1 & PAPER 3 SEPARATE)'} <<<")
