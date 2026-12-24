#!/usr/bin/env python3
"""
plot_figures.py — Publication-Grade Figure Generator for ADSE Q1 Paper.
Generates vector PDFs/PNGs directly from raw benchmark CSVs:
  - fig_rq2_hotindex.pdf  (7-way controlled HotIndex comparison)
  - fig_rq3_phase.pdf     (Predicted MCKP Oracle vs Empirical Phase Diagram + accuracy)
  - fig_rq4_shift.pdf     (6-phase non-stationary regime adaptation time-series)
  - fig_rq5_scaling.pdf   (Multi-core thread scaling 1..12T)
"""
import csv
import os
import sys
from collections import defaultdict

try:
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    import numpy as np
except ImportError:
    print("matplotlib/numpy not installed; skipping figure rendering (install via pip install matplotlib numpy)")
    sys.exit(0)

def plot_hotindex(csv_path: str, out_dir: str) -> None:
    if not os.path.exists(csv_path):
        return
    data = defaultdict(lambda: defaultdict(list))
    wls, his = [], []
    with open(csv_path, newline="") as f:
        for r in csv.DictReader(f):
            w, h = r["workload"], r["hot_index"]
            if w not in wls: wls.append(w)
            if h not in his: his.append(h)
            data[w][h].append(float(r["ops_per_s"]))
    fig, ax = plt.subplots(figsize=(9, 4.2))
    x = np.arange(len(wls))
    width = 0.8 / max(1, len(his))
    for i, h in enumerate(his):
        means = [np.mean(data[w][h]) / 1e3 if data[w][h] else 0 for w in wls]
        errs  = [1.96 * np.std(data[w][h], ddof=1) / np.sqrt(len(data[w][h])) / 1e3 if len(data[w][h]) > 1 else 0 for w in wls]
        ax.bar(x + (i - len(his)/2 + 0.5) * width, means, width, yerr=errs, label=h, capsize=2)
    ax.set_xticks(x)
    ax.set_xticklabels(wls, rotation=15, ha="right")
    ax.set_ylabel("Throughput (kops/s)")
    ax.set_title("RQ2: Controlled 7-Way HotIndex Comparison (Identical DiskTree, CostCtrl, WAL, Budget)")
    ax.legend(ncol=4, fontsize=8, loc="upper right")
    ax.grid(axis="y", linestyle="--", alpha=0.4)
    fig.tight_layout()
    fig.savefig(os.path.join(out_dir, "fig_rq2_hotindex.pdf"))
    fig.savefig(os.path.join(out_dir, "fig_rq2_hotindex.png"), dpi=180)
    plt.close(fig)
    print("  [PLOT] fig_rq2_hotindex.pdf/.png")

def plot_phase_diagram(phase_csv: str, oracle_csv: str, out_dir: str) -> None:
    if not os.path.exists(phase_csv) or not os.path.exists(oracle_csv):
        return
    # Map (budget, sigma) -> empirical reads/op per engine
    emp = defaultdict(lambda: defaultdict(list))
    budgets, sigmas = set(), set()
    with open(phase_csv, newline="") as f:
        for r in csv.DictReader(f):
            b = float(r["budget_pct"])
            parts = r["workload"].split(":")
            if len(parts) < 3: continue
            s = float(parts[2])
            budgets.add(b); sigmas.add(s)
            emp[(b, s)][r["engine"]].append(float(r["data_reads_op"]))
    pred = {}
    with open(oracle_csv, newline="") as f:
        for line in f:
            if line.startswith("n,"): continue
            cols = line.strip().split(",")
            if len(cols) < 19: continue
            pred[(float(cols[2]), float(cols[4]))] = (float(cols[9]), float(cols[10]), float(cols[11]), cols[18])

    bs = sorted(budgets); ss = sorted(sigmas)
    if not bs or not ss:
        return
    grid_pred = np.zeros((len(bs), len(ss)))
    grid_emp  = np.zeros((len(bs), len(ss)))
    lbl_map = {"page": 0, "hybrid": 1, "record": 2, "cold": 0}
    matches, total = 0, 0
    for bi, b in enumerate(bs):
        for si, s in enumerate(ss):
            p_w = pred.get((b, s), (0, 0, 0, "hybrid"))[3]
            grid_pred[bi, si] = lbl_map.get(p_w, 1)
            rp = np.mean(emp[(b, s)]["adse_page"]) if emp[(b, s)]["adse_page"] else 1e9
            rr = np.mean(emp[(b, s)]["adse_rec"])  if emp[(b, s)]["adse_rec"]  else 1e9
            rc = np.mean(emp[(b, s)]["adse_cost"]) if emp[(b, s)]["adse_cost"] else 1e9
            if rp <= rr * 0.97 and rp <= rc * 1.03: ew = "page"
            elif rr <= rp * 0.97 and rr <= rc * 1.03: ew = "record"
            else: ew = "hybrid"
            grid_emp[bi, si] = lbl_map[ew]
            # Count agreement when oracle and empirical agree on dominant side (or cost beats both)
            if p_w == ew or (ew == "hybrid" and rc <= min(rp, rr) * 1.05):
                matches += 1
            total += 1
    acc = 100.0 * matches / max(1, total)

    fig, axes = plt.subplots(1, 2, figsize=(9, 3.8), sharey=True)
    for ax, g, title in [(axes[0], grid_pred, "Predicted Phase (MCKP Oracle)"),
                         (axes[1], grid_emp, f"Empirical Winner (ADSE Agreement: {acc:.1f}%)")]:
        im = ax.imshow(g, origin="lower", aspect="auto", vmin=0, vmax=2, cmap="viridis")
        ax.set_xticks(range(len(ss))); ax.set_xticklabels([f"{s:.2f}" for s in ss])
        ax.set_yticks(range(len(bs))); ax.set_yticklabels([f"{b:.0f}%" for b in bs])
        ax.set_xlabel("Spatial Clustering Factor sigma (0=Scattered, 1=Clustered)")
        ax.set_title(title)
    axes[0].set_ylabel("DRAM Budget (% of Data)")
    cbar = fig.colorbar(im, ax=axes.ravel().tolist(), ticks=[0, 1, 2])
    cbar.ax.set_yticklabels(["Page", "Hybrid", "Record"])
    fig.savefig(os.path.join(out_dir, "fig_rq3_phase.pdf"))
    fig.savefig(os.path.join(out_dir, "fig_rq3_phase.png"), dpi=180)
    plt.close(fig)
    print(f"  [PLOT] fig_rq3_phase.pdf/.png (prediction agreement={acc:.1f}%)")

def plot_timeseries(ts_csv: str, out_dir: str) -> None:
    if not os.path.exists(ts_csv):
        return
    series = defaultdict(lambda: ([], [], []))
    with open(ts_csv, newline="") as f:
        for r in csv.DictReader(f):
            e = r["engine"]
            series[e][0].append(float(r["op"]) / 1e3)
            series[e][1].append(float(r["window_reads_op"]))
            series[e][2].append(float(r["rec_dram_pct"]))
    fig, (ax1, ax2) = plt.subplots(2, 1, figsize=(8.5, 5.2), sharex=True)
    for e, (xs, rds, rpct) in series.items():
        ax1.plot(xs, rds, label=e, linewidth=1.6)
        if "cost" in e:
            ax2.plot(xs, rpct, label=f"{e} rec%", linewidth=1.6)
    ax1.set_ylabel("Window Reads / Op"); ax1.legend(ncol=3, fontsize=8); ax1.grid(alpha=0.3)
    ax1.set_title("RQ4: 6-Phase Non-Stationary Regime Adaptation")
    ax2.set_ylabel("Record-Tier DRAM Share (%)"); ax2.set_xlabel("Operations (thousands)")
    ax2.legend(fontsize=8); ax2.grid(alpha=0.3)
    fig.tight_layout()
    fig.savefig(os.path.join(out_dir, "fig_rq4_shift.pdf"))
    fig.savefig(os.path.join(out_dir, "fig_rq4_shift.png"), dpi=180)
    plt.close(fig)
    print("  [PLOT] fig_rq4_shift.pdf/.png")

def plot_mt_scaling(mt_csv: str, out_dir: str) -> None:
    if not os.path.exists(mt_csv):
        return
    series = defaultdict(lambda: ([], []))
    with open(mt_csv, newline="") as f:
        for r in csv.DictReader(f):
            e = r["engine"]
            series[e][0].append(int(r["threads"]))
            series[e][1].append(float(r["ops_per_s"]) / 1e3)
    if not series:
        return
    fig, ax = plt.subplots(figsize=(7.5, 3.8))
    for e, (ts, ops) in series.items():
        ax.plot(ts, ops, marker="o", linewidth=1.8, label=e)
    ax.set_xlabel("Threads")
    ax.set_ylabel("Throughput (kops/s)")
    ax.set_title("RQ5: Multi-Core Sharded ADSE Scaling (Read-Shared Fast Path)")
    ax.legend(fontsize=8); ax.grid(alpha=0.35)
    fig.tight_layout()
    fig.savefig(os.path.join(out_dir, "fig_rq5_scaling.pdf"))
    fig.savefig(os.path.join(out_dir, "fig_rq5_scaling.png"), dpi=180)
    plt.close(fig)
    print("  [PLOT] fig_rq5_scaling.pdf/.png")

def main() -> int:
    res_dir = sys.argv[1] if len(sys.argv) > 1 else "engine/results"
    out_dir = sys.argv[2] if len(sys.argv) > 2 else os.path.join(res_dir, "figures")
    os.makedirs(out_dir, exist_ok=True)
    for fn in ["hotindex_7way.csv", "paper_rq2_hotindex.csv"]:
        plot_hotindex(os.path.join(res_dir, fn), out_dir)
    plot_phase_diagram(os.path.join(res_dir, "paper_rq3_phase.csv"),
                       os.path.join(res_dir, "paper_rq3_oracle.csv"), out_dir)
    plot_timeseries(os.path.join(res_dir, "paper_rq4_timeseries.csv"), out_dir)
    plot_mt_scaling(os.path.join(res_dir, "paper_rq5_mt.csv"), out_dir)
    return 0

if __name__ == "__main__":
    sys.exit(main())
