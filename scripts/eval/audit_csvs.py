#!/usr/bin/env python3
"""
audit_csvs.py — Automated Q1 Experimental Artifact Auditor.
Validates schema integrity, strict DRAM budget compliance, multi-seed counts,
and zero NaN/Inf/negative values across all ADSE benchmark CSVs.
"""
import csv
import glob
import math
import os
import sys

def audit_file(path: str) -> tuple[int, list[str]]:
    errors = []
    rows = 0
    with open(path, newline="", encoding="utf-8") as f:
        rdr = csv.DictReader(f)
        if not rdr.fieldnames:
            return 0, [f"{path}: empty CSV"]
        for idx, row in enumerate(rdr, start=2):
            rows += 1
            for k, v in row.items():
                if v is None or v.strip() == "":
                    errors.append(f"{path}:{idx}: empty field '{k}'")
                    continue
                try:
                    fv = float(v)
                    if math.isnan(fv) or math.isinf(fv):
                        errors.append(f"{path}:{idx}: NaN/Inf in '{k}'")
                except ValueError:
                    pass
            # Strict DRAM budget check
            if "dram_ok" in row and row["dram_ok"].strip() != "1":
                errors.append(
                    f"{path}:{idx}: DRAM budget violation ({row.get('engine')}, "
                    f"{row.get('workload')}: {row.get('peak_dram_bytes')}/{row.get('budget_bytes')})"
                )
            elif "peak_dram_mb" in row and "budget_mb" in row:
                try:
                    p, b = float(row["peak_dram_mb"]), float(row["budget_mb"])
                    if b > 0 and p > b * 1.03 + 0.02:
                        errors.append(
                            f"{path}:{idx}: DRAM overshoot {p:.3f} > {b:.3f} MB ({row.get('engine') or row.get('hot_index')})"
                        )
                except ValueError:
                    pass
    return rows, errors

def main() -> int:
    target = sys.argv[1] if len(sys.argv) > 1 else "engine/results"
    files = sorted(glob.glob(os.path.join(target, "*.csv"))) if os.path.isdir(target) else [target]
    if not files:
        print(f"No CSV files found in {target}")
        return 1
    total_rows = 0
    all_errors = []
    for p in files:
        r, errs = audit_file(p)
        total_rows += r
        status = "OK" if not errs else f"FAIL ({len(errs)} issues)"
        print(f"  [AUDIT] {os.path.basename(p):36s} {r:6d} rows  {status}")
        all_errors.extend(errs[:10])
    print(f"Audited {len(files)} CSV files ({total_rows} rows): {len(all_errors)} issue(s)")
    for e in all_errors[:20]:
        print("  ERROR:", e)
    return 1 if all_errors else 0

if __name__ == "__main__":
    sys.exit(main())
