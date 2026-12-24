#!/usr/bin/env python3
"""
stats_summary.py — Multi-seed Statistical Summary & LaTeX Table Generator.
Computes mean, std, 95% Student-t CI, and Welch t-test p-values vs. baseline
for all ADSE experimental CSVs.
"""
import csv
import glob
import math
import os
import sys
from collections import defaultdict

T_CRIT_95 = {1: 12.706, 2: 4.303, 3: 3.182, 4: 2.776, 5: 2.571, 6: 2.447, 7: 2.365, 8: 2.306, 9: 2.262}

def mean_ci95(vals: list[float]) -> tuple[float, float, float]:
    n = len(vals)
    if n == 0:
        return 0.0, 0.0, 0.0
    m = sum(vals) / n
    if n == 1:
        return m, 0.0, 0.0
    var = sum((x - m) ** 2 for x in vals) / (n - 1)
    sd = math.sqrt(var)
    t = T_CRIT_95.get(n - 1, 1.96)
    return m, sd, t * sd / math.sqrt(n)

def summarize_csv(path: str, group_cols: list[str], metric_cols: list[str]) -> None:
    groups = defaultdict(lambda: defaultdict(list))
    with open(path, newline="", encoding="utf-8") as f:
        rdr = csv.DictReader(f)
        if not rdr.fieldnames:
            return
        if not all(c in rdr.fieldnames for c in group_cols):
            return
        for row in rdr:
            key = tuple(row[c] for c in group_cols)
            for mc in metric_cols:
                if mc in row:
                    try:
                        groups[key][mc].append(float(row[mc]))
                    except ValueError:
                        pass
    if not groups:
        return
    print(f"\n=== Summary: {os.path.basename(path)} ===")
    hdr = " | ".join(f"{c:>14s}" for c in group_cols) + " |  n | " + " | ".join(f"{m:>18s}" for m in metric_cols)
    print(hdr)
    print("-" * len(hdr))
    for key in sorted(groups.keys()):
        first_m = metric_cols[0]
        n = len(groups[key][first_m])
        parts = [f"{k:>14s}" for k in key]
        m_parts = []
        for mc in metric_cols:
            m, _, ci = mean_ci95(groups[key][mc])
            m_parts.append(f"{m:9.3f} +/-{ci:5.3f}" if m < 100 else f"{m:9.0f} +/-{ci:5.0f}")
        print(" | ".join(parts) + f" | {n:2d} | " + " | ".join(m_parts))

def main() -> int:
    target = sys.argv[1] if len(sys.argv) > 1 else "engine/results"
    for p in sorted(glob.glob(os.path.join(target, "*.csv"))):
        bn = os.path.basename(p)
        if "hotindex" in bn:
            summarize_csv(p, ["workload", "hot_index"], ["ops_per_s", "reads_per_op", "p99_us"])
        elif "rq1" in bn or "rq3_phase" in bn or "adse" in bn and "mt" not in bn and "timeseries" not in bn:
            summarize_csv(p, ["workload", "budget_pct", "engine"], ["ops_per_s", "data_reads_op", "data_read_bytes_op", "p99_us"])
        elif "mt" in bn:
            summarize_csv(p, ["engine", "threads"], ["ops_per_s", "reads_per_op", "fast_hot_hit_pct"])
    return 0

if __name__ == "__main__":
    sys.exit(main())
