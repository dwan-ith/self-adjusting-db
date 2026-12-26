#!/usr/bin/env python3
"""Rigorous evaluator for WP1 (Gate A) and WP2 (Gate B) results."""
import csv
import math
from collections import defaultdict

ROOT = "/run/media/apps/Documents/College/RVCE/EL/self-adjusting-db"

def analyze_gate_a():
    print("=" * 80)
    print("WP1 — GATE A ANALYSIS (990 runs: 3 budgets x 5 workloads x D x digest_share x 3 seeds)")
    print("=" * 80)
    with open(f"{ROOT}/engine/results/wp1_gateA.csv") as f:
        rows = list(csv.DictReader(f))
    print(f"Total rows: {len(rows)}")

    # Check DRAM compliance
    overs = []
    for r in rows:
        ratio = float(r["peak_dram_bytes"]) / float(r["budget_bytes"])
        if ratio > 1.01:
            overs.append((ratio, r["budget_pct"], r["workload"], r["digest_every"], r["digest_share"]))
    if overs:
        overs.sort(reverse=True)
        print(f"DRAM > 101% count: {len(overs)} (worst: {overs[0][0]*100:.2f}% at B={overs[0][1]}% {overs[0][2]} D={overs[0][3]} ds={overs[0][4]})")
    else:
        print("DRAM compliance: ALL 990 rows <= 101% of budget.")

    # Aggregate over seeds
    agg = defaultdict(list)
    for r in rows:
        key = (float(r["budget_pct"]), r["workload"], r["digest_every"], r["digest_share"])
        rd = float(r["data_reads_op"])
        wr = float(r["data_writes_op"])
        rb = float(r["data_read_bytes_op"])
        wb = float(r["data_write_bytes_op"])
        agg[key].append((rd, wr, rd + wr, rb + wb, float(r["peak_dram_bytes"]) / float(r["budget_bytes"])))

    mean = {}
    for k, vals in agg.items():
        n = len(vals)
        mean[k] = tuple(sum(v[i] for v in vals) / n for i in range(5))

    budgets = sorted({k[0] for k in mean})
    wls = ["ycsb-c", "ycsb-a", "hotspot", "uniform", "phase:0.99:0.00:0.50:0.00"]
    ds_list = ["0.00", "0.05", "0.15", "0.30", "0.50"]
    d_active = ["10000", "1000", "100", "10"]

    for B in budgets:
        print(f"\n--- Budget = {B:.0f}% DRAM (total physical I/Os = reads + writes per op; mean of 3 seeds) ---")
        # Criterion 3: D=off vs nodig
        off_penalties = []
        for w in wls:
            m_no = mean[(B, w, "nodig", "-1")]
            m_off = mean[(B, w, "off", "0.00")]
            pen_io = 100.0 * (m_off[2] - m_no[2]) / m_no[2] if m_no[2] > 0 else 0.0
            pen_b  = 100.0 * (m_off[3] - m_no[3]) / m_no[3] if m_no[3] > 0 else 0.0
            off_penalties.append((w, m_no[2], m_off[2], pen_io, pen_b))
        print("  D=off (ds=0.00) vs no-digests overhead:")
        for w, no_io, off_io, pio, pb in off_penalties:
            print(f"    {w:26s}: nodig={no_io:.4f}  off={off_io:.4f}  delta_io={pio:+.2f}%  delta_bytes={pb:+.2f}%")

        # Table of active D x workload
        print(f"\n  {'Workload':26s} {'D':>6s} | " + " ".join(f"ds={d:>4s}" for d in ds_list) + " | best_ds  min_io  worst_ds  spread%")
        best_ds_set = set()
        # For each fixed ds, measure max % penalty vs oracle best_ds across all (w, D) cells
        # And for each (w, D) cell, check if oracle beats ALL fixed ds? Wait: Gate A criterion 2 says:
        # "picking the right digest share cuts physical I/O by at least 15% over every fixed digest cap
        # on at least two (workload, D) cells where digests are on" -> i.e. for EVERY fixed ds_f,
        # there exist >= 2 cells where best_ds cuts I/O by >= 15% vs ds_f!
        fixed_wins_15_io = {d: [] for d in ds_list}
        fixed_wins_15_bytes = {d: [] for d in ds_list}
        for w in wls:
            for D in d_active:
                ios = {d: mean[(B, w, D, d)][2] for d in ds_list}
                bys = {d: mean[(B, w, D, d)][3] for d in ds_list}
                best_d = min(ds_list, key=lambda d: ios[d])
                worst_d = max(ds_list, key=lambda d: ios[d])
                best_ds_set.add(float(best_d))
                spread = 100.0 * (ios[worst_d] - ios[best_d]) / ios[worst_d] if ios[worst_d] > 0 else 0.0
                for d in ds_list:
                    gain_io = 100.0 * (ios[d] - ios[best_d]) / ios[d] if ios[d] > 0 else 0.0
                    best_b = min(bys.values())
                    gain_b = 100.0 * (bys[d] - best_b) / bys[d] if bys[d] > 0 else 0.0
                    if gain_io >= 15.0:
                        fixed_wins_15_io[d].append((w, D, best_d, gain_io))
                    if gain_b >= 15.0:
                        fixed_wins_15_bytes[d].append((w, D, best_d, gain_b))
                vals_str = " ".join(f"{ios[d]:7.4f}" for d in ds_list)
                print(f"  {w:26s} {D:>6s} | {vals_str} | {best_d:>6s}  {ios[best_d]:6.4f}   {worst_d:>6s}   {spread:5.1f}%")

        shift_pp = 100.0 * (max(best_ds_set) - min(best_ds_set)) if best_ds_set else 0.0
        print(f"\n  Gate A Summary @ B={B:.0f}%:")
        print(f"    (1) Best digest_share range: {min(best_ds_set)*100:.0f}% .. {max(best_ds_set)*100:.0f}% (shift = {shift_pp:.0f} pp; target >= 10 pp)")
        print(f"    (2) Cells with >=15% physical I/O (count) cut over each fixed cap:")
        for d in ds_list:
            top = sorted(fixed_wins_15_io[d], key=lambda x: -x[3])[:3]
            top_s = ", ".join(f"{w}@{D}(best={bd},-{g:.1f}%)" for w, D, bd, g in top)
            print(f"        vs fixed ds={d}: {len(fixed_wins_15_io[d]):2d} cells (bytes: {len(fixed_wins_15_bytes[d]):2d}) | top: {top_s}")
        max_off = max(abs(x[3]) for x in off_penalties)
        print(f"    (3) Max |D=off vs nodig| overhead: {max_off:.2f}% (target <= 2.0%)")


def analyze_gate_b():
    print("\n" + "=" * 80)
    print("WP2 — GATE B ANALYSIS (378/378 frozen p1_heldout.csv)")
    print("=" * 80)
    with open(f"{ROOT}/engine/results/p1_heldout.csv") as f:
        rows = list(csv.DictReader(f))
    print(f"Total rows: {len(rows)}")

    # Check DRAM compliance
    max_ratio = 0.0
    worst_dram = None
    over_1pct = 0
    for r in rows:
        ratio = float(r["peak_dram_bytes"]) / float(r["budget_bytes"])
        if ratio > max_ratio:
            max_ratio = ratio
            worst_dram = (r["engine"], r["budget_pct"], r["workload"], ratio)
        if ratio > 1.01:
            over_1pct += 1
    print(f"DRAM compliance: max peak/budget = {max_ratio*100:.2f}% ({worst_dram[0]} @ {worst_dram[1]}% {worst_dram[2]}), rows > 101%: {over_1pct}")

    by_cell = defaultdict(dict)
    for r in rows:
        wl = r["workload"].replace("trace-scrambled:data/traces/", "").replace(".bin", "")
        by_cell[(float(r["budget_pct"]), wl)][r["engine"]] = (
            float(r["data_reads_op"]),
            float(r["data_writes_op"]),
            float(r["rec_dram_pct"]),
            float(r["page_dram_pct"]),
        )

    statics = ["adse_page", "adse_rec", "adse_5050", "adse_kappa"]
    dyn = ["adse_sim", "adse_ackey", "adse_ghost", "adse_cost", "zzt"]
    # Note: twitter_018 and twitter_052 at 5% were dev-seen; all others are held out
    dev_seen = {(5.0, "twitter_018"), (5.0, "twitter_052")}

    print("\n--- Regret vs Best Static Rule (reads/op) across all 42 (budget, workload) cells ---")
    for metric_idx, mname in [(0, "reads/op"), (None, "reads+writes/op")]:
        print(f"\nMetric: {mname}")
        for scope_name, pred in [("ALL 42 CELLS", lambda k: True),
                                 ("HELD-OUT ONLY (40 cells)", lambda k: k not in dev_seen),
                                 ("SYNTHETIC (24 cells, seed 3)", lambda k: not k[1].startswith(("twitter_", "meta_"))),
                                 ("REAL TRACES (18 cells)", lambda k: k[1].startswith(("twitter_", "meta_")))]:
            print(f"  [{scope_name}]")
            for e in dyn + statics:
                regs = []
                gt5 = []
                for k, engs in sorted(by_cell.items()):
                    if not pred(k) or e not in engs:
                        continue
                    def val(en):
                        return engs[en][0] if metric_idx == 0 else (engs[en][0] + engs[en][1])
                    best_s = min(val(s) for s in statics if s in engs)
                    v = val(e)
                    reg = 100.0 * (v - best_s) / best_s if best_s > 0 else 0.0
                    regs.append((reg, k, v, best_s))
                    if reg > 5.0:
                        gt5.append((reg, k))
                regs.sort(key=lambda x: x[0])
                med = regs[len(regs)//2][0]
                mean_r = sum(x[0] for x in regs) / len(regs)
                worst = regs[-1]
                print(f"    {e:11s}: mean={mean_r:+6.2f}%  med={med:+6.2f}%  max={worst[0]:+6.2f}% ({worst[1][1]}@{worst[1][0]:.0f}%)  >5%: {len(gt5)}/{len(regs)}")

    print("\n--- Detailed Twitter/Meta & Worst-Case Cells (reads/op; [rec%]) ---")
    print(f"  {'B%':>3s} {'Workload':26s} | {'page':>6s} {'rec':>6s} {'5050':>6s} {'kappa':>6s} | {'sim':>6s} {'ackey':>6s} {'cost':>6s} {'zzt':>6s} | sim_vs_bs  sim_vs_zzt")
    for (B, wl), engs in sorted(by_cell.items()):
        best_s = min(engs[s][0] for s in statics if s in engs)
        sim = engs["adse_sim"][0]
        zzt = engs["zzt"][0]
        reg_bs = 100.0 * (sim - best_s) / best_s
        reg_zzt = 100.0 * (sim - zzt) / zzt
        if reg_bs > 2.5 or reg_zzt > 2.0 or wl.startswith(("twitter_", "meta_")) or wl == "multiphase":
            print(f"  {B:3.0f} {wl:26s} | {engs['adse_page'][0]:6.4f} {engs['adse_rec'][0]:6.4f} {engs['adse_5050'][0]:6.4f} {engs['adse_kappa'][0]:6.4f} | "
                  f"{sim:6.4f} {engs['adse_ackey'][0]:6.4f} {engs['adse_cost'][0]:6.4f} {zzt:6.4f} | {reg_bs:+7.2f}%   {reg_zzt:+7.2f}%")

if __name__ == "__main__":
    analyze_gate_a()
    analyze_gate_b()
