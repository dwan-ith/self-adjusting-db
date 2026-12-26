"""Summarise engine/results/p1_heldout.csv: reads per op by policy, and regret of each
policy against the best FIXED rule chosen afterwards for each cell."""
import csv, math, sys
from collections import defaultdict

FIXED = ["adse_page", "adse_rec", "adse_5050", "adse_kappa"]
ALL = FIXED + ["adse_cost", "adse_ghost", "adse_ackey", "adse_sim", "zzt"]
rows = csv.DictReader(open(sys.argv[1] if len(sys.argv) > 1 else "engine/results/p1_heldout.csv"))
cell = defaultdict(dict)
bad = 0
for r in rows:
    w = r["workload"].split("/")[-1].replace(".bin", "").replace("phase:0.99:", "clust ").replace(":0.00:0.00", "")
    cell[(float(r["budget_pct"]), r["workload"].startswith("trace"), w, r["seed"])][r["engine"]] = (
        float(r["data_reads_op"]), float(r["data_writes_op"]))
    bad += r["dram_ok"] != "1"
full = {k: v for k, v in cell.items() if all(e in v for e in ALL)}
print(f"{len(full)} complete cells of {len(cell)}; runs over the memory budget: {bad}\n")
print("| budget | workload | seed | " + " | ".join(a.replace("adse_", "") for a in ALL) + " | sim vs best fixed |")
print("|---|---|---|" + "---:|" * (len(ALL) + 1))
for k in sorted(full, key=lambda k: (k[0] != 5, k)):
    v = full[k]
    lo = min(v[e][0] for e in ALL)
    bf = min(v[e][0] for e in FIXED)
    print(f"| {k[0]:g}% | {k[2]} | {k[3]} | " + " | ".join(
        ("**%.3f**" if v[e][0] == lo else "%.3f") % v[e][0] for e in ALL) + f" | {100 * (v['adse_sim'][0] / bf - 1):+.1f}% |")
print("\nRegret in reads against the best fixed rule per cell (geometric mean / worst); wins = strictly fewest reads vs sim")
for tr in (False, True, None):
    sel = [v for k, v in full.items() if tr is None or k[1] == tr]
    if not sel: continue
    print({False: "synthetic", True: "real traces", None: "all"}[tr], f"({len(sel)} cells)")
    for e in ALL:
        q = [v[e][0] / min(v[f][0] for f in FIXED) for v in sel]
        gm = math.exp(sum(map(math.log, q)) / len(q)) - 1
        beat = sum(v["adse_sim"][0] < v[e][0] * 0.99 for v in sel)
        lose = sum(v["adse_sim"][0] > v[e][0] * 1.01 for v in sel)
        print(f"  {e:11s} mean {100 * gm:+6.1f}%  worst {100 * (max(q) - 1):+6.1f}%   sim better/worse by >1%: {beat}/{lose}")
