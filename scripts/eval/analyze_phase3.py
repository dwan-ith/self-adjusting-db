#!/usr/bin/env python3
"""Evaluator for Phase 3: WP1 Criterion 3 fix, WP3 Gate C (3-way minisim), WP4 Gate D (canon vs prolly vs btree)."""
import csv
from collections import defaultdict

ROOT = "/run/media/apps/Documents/College/RVCE/EL/self-adjusting-db"

def load_agg(path):
    agg = defaultdict(list)
    with open(path) as f:
        for r in csv.DictReader(f):
            wl = r["workload"].replace("trace-native:data/traces/", "nat:").replace("trace-scrambled:data/traces/", "scr:").replace(".tr2", "").replace(".bin", "")
            k = (float(r["budget_pct"]), wl, r["digest_every"], r["digest_share"], r["engine"])
            rd = float(r["data_reads_op"])
            wr = float(r["data_writes_op"])
            rb = float(r["data_read_bytes_op"])
            wb = float(r["data_write_bytes_op"])
            dram = float(r["peak_dram_bytes"]) / float(r["budget_bytes"])
            agg[k].append((rd, wr, rd + wr, rb + wb, dram))
    mean = {}
    for k, vals in agg.items():
        n = len(vals)
        mean[k] = tuple(sum(v[i] for v in vals) / n for i in range(5))
    return mean

def eval_c3():
    print("# Phase 3 Evaluation Report — WP1 Criterion (3), WP3 (Gate C), and WP4 (Gate D)\n")
    m = load_agg(f"{ROOT}/engine/results/wp1_c3_fixed.csv")
    print("## 1. WP1 Criterion (3) Verification (`D = off` vs No-Digests Overhead)\n")
    print("| Budget | Workload | `nodig` I/O | `off (ds=0)` I/O | `off` delta | `sim3 (auto)` I/O | `sim3` delta | Max DRAM% |")
    print("|---:|---|---:|---:|---:|---:|---:|---:|")
    worst_off, worst_sim3 = 0.0, 0.0
    for B in [5.0, 10.0]:
        for W in ["ycsb-c", "ycsb-a", "hotspot", "uniform", "phase:0.99:0.00:0.50:0.00"]:
            no = m[(B, W, "nodig", "-1", "adse_simcanon")]
            of = m[(B, W, "off", "0.00", "adse_simcanon")]
            s3 = m[(B, W, "off", "auto", "adse_sim3canon")]
            do = 100.0 * (of[2] - no[2]) / no[2]
            d3 = 100.0 * (s3[2] - no[2]) / no[2]
            worst_off = max(worst_off, abs(do))
            worst_sim3 = max(worst_sim3, abs(d3))
            print(f"| {B:.0f}% | `{W}` | {no[2]:.4f} | {of[2]:.4f} | {do:+.2f}% | {s3[2]:.4f} | {d3:+.2f}% | {max(of[4], s3[4])*100:.2f}% |")
    print(f"\n**WP1 Criterion (3) Verdict:** max `|D=off vs nodig|` = `{worst_off:.2f}%` (fixed `ds=0`), `{worst_sim3:.2f}%` (`adse_sim3canon` auto). Target: `<= 2.0%`.\n")

def eval_gate_c():
    m = load_agg(f"{ROOT}/engine/results/wp3_gateC.csv")
    print("## 2. WP3 — Gate C: 3-Way Controller (`adse_sim3canon`) vs Fixed Digest Shares\n")
    ds_list = ["0.00", "0.05", "0.15", "0.30", "0.50"]
    wls = ["ycsb-c", "ycsb-a", "hotspot", "uniform", "phase:0.99:0.00:0.50:0.00"]
    for B in [5.0, 10.0]:
        print(f"### Budget = {B:.0f}% DRAM (`reads + writes` per op, mean of 3 seeds)\n")
        print("| Workload | `D` | `ds=0` | `ds=0.05` | `ds=0.15` | `ds=0.30` | `ds=0.50` | Best Fixed | **`sim3` (auto)** | Regret vs Best | Best Fixed vs Worst |")
        print("|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|")
        regs_sim3 = []
        regs_fixed = {d: [] for d in ds_list}
        for W in wls:
            for D in ["1000", "100", "10"]:
                fios = {d: m[(B, W, D, d, "adse_simcanon")][2] for d in ds_list}
                best_d = min(ds_list, key=lambda d: fios[d])
                best_v = fios[best_d]
                worst_v = max(fios.values())
                s3_v = m[(B, W, D, "auto", "adse_sim3canon")][2]
                reg = 100.0 * (s3_v - best_v) / best_v
                regs_sim3.append((reg, W, D, best_d, s3_v, best_v))
                for d in ds_list:
                    regs_fixed[d].append(100.0 * (fios[d] - best_v) / best_v)
                spread = 100.0 * (worst_v - best_v) / worst_v
                print(f"| `{W}` | {D} | {fios['0.00']:.4f} | {fios['0.05']:.4f} | {fios['0.15']:.4f} | {fios['0.30']:.4f} | {fios['0.50']:.4f} | {best_v:.4f} (`{best_d}`) | **{s3_v:.4f}** | {reg:+.2f}% | {spread:.1f}% |")
        mean_s3 = sum(x[0] for x in regs_sim3) / len(regs_sim3)
        max_s3 = max(regs_sim3, key=lambda x: x[0])
        print(f"\n**Summary @ {B:.0f}% DRAM (15 active `(workload, D)` cells):**")
        print(f"- **`adse_sim3canon` (auto):** mean regret = `{mean_s3:+.2f}%`, max regret = `{max_s3[0]:+.2f}%` (`{max_s3[1]}@{max_s3[2]}`, best=`{max_s3[3]}`)")
        for d in ds_list:
            mr = sum(regs_fixed[d]) / len(regs_fixed[d])
            mx = max(regs_fixed[d])
            print(f"- Fixed `ds={d}`: mean regret = `{mr:+.2f}%`, max regret = `{mx:+.2f}%`")
        print()

def eval_gate_d():
    m = load_agg(f"{ROOT}/engine/results/wp4_gateD.csv")
    print("## 3. WP4 — Gate D: Fair Same-Stack Comparison (`canon` vs `prolly` vs `btree`)\n")
    print("All three trees run inside the exact same `adse` + `nstore` + WAL + `minisim` stack.\n")
    synth_wls = ["ycsb-c", "ycsb-a", "ycsb-d", "hotspot", "multiphase", "phase:0.99:0.00:0.50:0.00"]
    for B in [5.0, 10.0]:
        print(f"### Synthetic Workloads @ {B:.0f}% DRAM (`reads+writes` per op; mean of 3 seeds)\n")
        print("| Workload | `btree` (`nodig`) | `D=off` canon / prolly | `D=1000` canon / prolly | `D=100` canon / prolly | `D=10` canon / prolly | canon vs prolly @ `D=10` |")
        print("|---|---:|---:|---:|---:|---:|---:|")
        for W in synth_wls:
            bt = m[(B, W, "nodig", "-1", "adse_sim")][2]
            cells = []
            for D in ["off", "1000", "100", "10"]:
                c = m[(B, W, D, "auto", "adse_sim3canon")][2]
                p = m[(B, W, D, "auto", "adse_sim3prolly")][2]
                cells.append((c, p))
            c10, p10 = cells[3]
            diff10 = 100.0 * (c10 - p10) / p10
            print(f"| `{W}` | {bt:.4f} | {cells[0][0]:.4f} / {cells[0][1]:.4f} | {cells[1][0]:.4f} / {cells[1][1]:.4f} | {cells[2][0]:.4f} / {cells[2][1]:.4f} | {c10:.4f} / {p10:.4f} | {diff10:+.2f}% |")
        print()

    print("### Real Traces — Native Order (`.tr2`) vs Scrambled (`.bin`) @ 5% and 10% DRAM\n")
    print("| Budget | Trace | `btree` (`nodig`) | `D=off` canon / prolly | `D=100` canon / prolly | `D=10` canon / prolly | canon vs prolly @ `D=10` |")
    print("|---:|---|---:|---:|---:|---:|---:|")
    traces = ["twitter_017", "twitter_018", "twitter_024", "twitter_052", "meta_kv1"]
    for B in [5.0, 10.0]:
        for t in traces:
            for pref in ["nat:", "scr:"]:
                W = pref + t
                if (B, W, "nodig", "-1", "adse_sim") not in m:
                    continue
                bt = m[(B, W, "nodig", "-1", "adse_sim")][2]
                c0, p0 = m[(B, W, "off", "auto", "adse_sim3canon")][2], m[(B, W, "off", "auto", "adse_sim3prolly")][2]
                c100, p100 = m[(B, W, "100", "auto", "adse_sim3canon")][2], m[(B, W, "100", "auto", "adse_sim3prolly")][2]
                c10, p10 = m[(B, W, "10", "auto", "adse_sim3canon")][2], m[(B, W, "10", "auto", "adse_sim3prolly")][2]
                d10 = 100.0 * (c10 - p10) / p10
                print(f"| {B:.0f}% | `{W}` | {bt:.4f} | {c0:.4f} / {p0:.4f} | {c100:.4f} / {p100:.4f} | {c10:.4f} / {p10:.4f} | {d10:+.2f}% |")
    print()

if __name__ == "__main__":
    eval_c3()
    eval_gate_c()
    eval_gate_d()
