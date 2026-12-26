#!/usr/bin/env python3
"""
wp1_gate_a.py — Objective Gate A Evaluator for WP1 (Three-Way Memory Split).

Checks all three pre-registered Gate A criteria from the Papers 1 + 3 plan:
  1. Best digest share differs between workloads or values of D.
  2. Every single fixed three-way split is >= 15% worse than the best split
     in at least one cell.
  3. The best split beats today's shared page cache (digest_share='shared')
     by >= 10% in cells with D <= 1000 (and > 0).
"""
import csv
import sys
from collections import defaultdict


def main() -> int:
    path = sys.argv[1] if len(sys.argv) > 1 else "engine/results/wp1_gate_a.csv"
    rows = list(csv.DictReader(open(path, newline="", encoding="utf-8")))
    if not rows:
        print(f"No rows in {path}")
        return 1

    # Aggregate mean total_io_op per (workload, budget_pct, digest_every, digest_share, rec_share)
    agg = defaultdict(list)
    dram_viol = 0
    for r in rows:
        if r.get("dram_ok") != "1":
            dram_viol += 1
        cell = (r["workload"], float(r["budget_pct"]), int(r["digest_every"]))
        split = (r["digest_share"], r["rec_share"])
        agg[(cell, split)].append(float(r["total_io_op"]))

    by_cell = defaultdict(dict)
    for (cell, split), vals in agg.items():
        by_cell[cell][split] = sum(vals) / len(vals)

    # Track best split per cell, and worst regret per fixed split
    all_fixed_splits = sorted({s for s in (sp for _, sp in agg.keys()) if s[0] != "shared"})
    best_per_cell = {}
    worst_regret = {s: 0.0 for s in all_fixed_splits}
    worst_cell = {s: None for s in all_fixed_splits}
    dshares_best = set()
    d1000_gains = []

    print(f"Loaded {len(rows)} rows across {len(by_cell)} cells ({dram_viol} DRAM violations > 1%).\n")
    print(f"{'workload':10s} {'B%':>4s} {'D':>6s} | {'best_split':>16s} {'best_io':>8s} | {'shared_best':>8s} {'gain%':>7s}")
    print("-" * 74)
    for cell in sorted(by_cell.keys()):
        wl, b, d = cell
        splits = by_cell[cell]
        fixed = {s: v for s, v in splits.items() if s[0] != "shared"}
        if not fixed:
            continue
        bs, bv = min(fixed.items(), key=lambda kv: kv[1])
        best_per_cell[cell] = (bs, bv)
        dshares_best.add(bs[0])
        for s in all_fixed_splits:
            if s in fixed and bv > 0:
                reg = 100.0 * (fixed[s] - bv) / bv
                if reg > worst_regret[s]:
                    worst_regret[s] = reg
                    worst_cell[s] = cell
        shared = [v for s, v in splits.items() if s[0] == "shared"]
        sv = min(shared) if shared else float("nan")
        gain = 100.0 * (sv - bv) / sv if (shared and sv > 0) else float("nan")
        if 0 < d <= 1000 and shared and sv > 0:
            d1000_gains.append((cell, gain, bv, sv))
        print(f"{wl:10s} {b:4.1f} {d:6d} | {bs[0]+'/'+bs[1]:>16s} {bv:8.4f} | {sv:8.4f} {gain:+6.2f}%")

    print("\n--- Fixed Split Worst-Case Regret ---")
    for s in all_fixed_splits:
        print(f"  {s[0]:>6s}/{s[1]:<5s}: worst +{worst_regret[s]:6.2f}% at {worst_cell[s]}")

    g1 = len(dshares_best) >= 2
    g2 = all(worst_regret[s] >= 15.0 for s in all_fixed_splits) if all_fixed_splits else False
    g3_best = max((g for _, g, _, _ in d1000_gains), default=-999.0)
    g3_hits = [(c, g) for c, g, _, _ in d1000_gains if g >= 10.0]
    g3 = len(g3_hits) > 0

    print("\n=== GATE A SUMMARY ===")
    print(f"  Criterion 1 (best digest share varies across wl/D): {'PASS' if g1 else 'FAIL'}  (distinct={sorted(dshares_best)})")
    print(f"  Criterion 2 (every fixed 3-way split >=15% worse somewhere): {'PASS' if g2 else 'FAIL'}")
    print(f"  Criterion 3 (best split beats shared page cache by >=10% for D<=1000): {'PASS' if g3 else 'FAIL'}  (max_gain={g3_best:+.2f}%, hitting_cells={len(g3_hits)}/{len(d1000_gains)})")
    overall = g1 and g2 and g3
    print(f"  OVERALL GATE A: {'PASS — Proceed to WP2 + WP3 (joint paper)' if overall else 'FAIL — Re-evaluate Section 7 (separate papers)'}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
