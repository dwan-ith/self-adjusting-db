# Joint Paper (Papers 1 + 3): WP0 & WP1 Gate A Results

**Working Title:** *Fixed on Disk, Adaptive in Memory: Sharing Memory between Pages, Records and Digests in a History-Independent Storage Engine*  
**Branch:** `paper-1-work` (fast-forwarded from `origin/paper-integration` `d884584`)  
**Date:** 2026-12-26  
**Raw Data:** `engine/results/wp1_gate_a.csv` (108 rows, 0 DRAM violations > 1%)  
**Analyzer:** `scripts/eval/wp1_gate_a.py`

---

## 1. Executive Summary

- **WP0 (Clean Base & ≤ 1% Memory Limit):**
  - Fixed the 3–4% `ycsb-d` memory overshoot in both `adse_rec` (`cost_ctrl.c`) and `zzt` (`zzt.c`), plus accounted for `cbt.c`'s per-node digest state (`st[]` and `pt[]`) inside `fixed_overhead()` (`cost_ctrl.c`).
  - Verified **`ycsb-d` (`n = 262,144`, `5%` DRAM)**: `adse_rec`, `zzt`, and `adse_sim` all stayed at **`1.68 / 1.68 MB`**.
  - Verified **all 108 WP1 runs**: **`0` DRAM violations > 1%**.
  - Verified **`test_adse`** (all 7 differential configs incl. `minisim`/`ghost`, canonical independence `shape=85dd57646d43243d`, 4 regimes, 4-round kill recovery) and **`test_zzt`** (differential + dirty-hot crash recovery + 4 kill rounds): **ALL PASS**.
- **WP1 (Three-Way Memory Split — Gate A):**
  - **PASS** on all three pre-registered Gate A criteria:
    1. Best `digest_share` differs across workloads / `D`: **`['0.0', '0.25', 'pin']`** (**PASS**).
    2. Every single fixed 3-way split is ≥ 15% worse than the best split somewhere: **`+48.75%` to `+276.13%`** worst-case regret (**PASS**).
    3. Best split beats today's shared page cache (`digest_share=shared`) by ≥ 10% for `D ≤ 1,000`: **`+20.71%`** at `(ycsb-a, 5%, D=100)` (`1.1201` vs. `1.4127` I/Os/op; **PASS**).

---

## 2. WP0 — Verification & Memory Budget Fixes

### Environment
- **Disk free:** `77.96 GB` free on `C:\` (above the `10 GB` safety threshold).
- **Compiler:** MSYS2 UCRT64 GCC 15.2.0 (`-std=c11 -O3 -march=native -Wall -Wextra`).
- **I/O mode:** Direct unbuffered I/O (`FILE_FLAG_NO_BUFFERING`, 4 KB aligned via `nstore.c`).

### Code Changes
1. **`engine/src/cost_ctrl.c`:**
   - Added a hard DRAM budget guard inside `cc_tick()` for *all* policies (previously only `minisim`/`ghost` returned memory when inserts grew `nstore` metadata or pinned inner nodes).
   - Updated `fixed_overhead()` to include `dt_dram_bytes() - ns_resident_bytes()` so `cbt.c`'s digest state arrays (`st[]` and `pt[]`, ~92 KB at 262k keys) are charged to the strict budget.
2. **`engine/src/zzt.c`:**
   - Added `zzt_enforce_budget()` to refresh cold page-cache limits and shrink the hot tier if pinned inner nodes grow past `total_budget`.

### `ycsb-d` Budget Check (`n = 262,144 × 120 B`, `5%` DRAM = `1.68 MB`, `20k warm + 60k ops`, seed 3)

| Engine | Ops/s | p99 (us) | Reads/op | Writes/op | WAL B/op | Peak DRAM / Budget |
|---|---:|---:|---:|---:|---:|---:|
| `adse_rec` | 15,919 | 322.1 | **0.3392** *(was 0.558)* | 0.0034 | 7 | **1.68 / 1.68 MB** |
| `zzt` | 15,630 | 336.4 | 0.3491 | 0.0031 | 7 | **1.68 / 1.68 MB** |
| `adse_sim` | 16,671 | 310.4 | 0.3417 | 0.0034 | 7 | **1.68 / 1.68 MB** |

### Core Test Suite Results
- **`test_adse`:** **PASS**
  - `diff btree cost_model`: PASS (`hot=6 hits=58 1->2=43 2->1=0 dram=338848/393216`)
  - `diff canon cost_model`: PASS (`hot=13 hits=258 1->2=43 2->1=0 dram=350897/393216`)
  - `diff szx cost_model`: PASS (`hot=9 hits=136 1->2=25 2->1=0 dram=266050/393216`)
  - `diff btree cost_adapt`: PASS (`hot=6 hits=58 1->2=43 2->1=0 dram=346648/393216`)
  - `diff btree minisim`: PASS (`hot=93 hits=2407 dram=353688/393216`)
  - `diff canon minisim`: PASS (`hot=93 hits=2407 dram=365737/393216`)
  - `diff btree ghost`: PASS (`hot=93 hits=2407 dram=365976/393216`)
  - `canonical independence (DT_CANON + POL_COST_MODEL + crash)`: PASS (`shape=85dd57646d43243d`)
  - `regime adaptation (n=16384, budget=220 KB, reads/op)`:
    - `scattered`: `page_only=0.8590`, `rec_only=0.0936`, `kappa=8=0.0936`, `cost_model=0.0936` (`16.0%` rec), **`minisim=0.0937`**
    - `clustered`: `page_only=0.0744`, `rec_only=0.0450`, `kappa=8=0.1281`, `cost_model=0.1343` (`23.8%` rec), **`minisim=0.0451`**
    - `uniform`: `page_only=0.9587`, `rec_only=0.9504`, `kappa=8=0.9595`, `cost_model=0.9598` (`0.6%` rec), **`minisim=0.9574`**
    - `mixed`: `page_only=0.6801`, `rec_only=0.0929`, `kappa=8=0.1881`, `cost_model=0.1680` (`20.1%` rec), **`minisim=0.1152`**
  - `process-kill durability (DT_CANON, cost_model & minisim alternating)`: PASS (4 kills, 1,209 ops, 4 in-flight)
- **`test_zzt`:** **PASS**
  - Differential + dirty-hot crash recovery: PASS (`hot_hits=1324, dram=429980/524288`)
  - Process-kill durability: PASS (4 kills, 1,176 ops, 4 in-flight)

---

## 3. WP1 Instrumentation & Smoke Test (`ycsb-a`, `D = 100`, `REC_SHARE = 0.50`)

Added `F_DIGEST` node class (bit 3 in `ns_entry.flags`, zero extra bytes/node) with optional separate digest ring `dring` & `d_budget` (`nstore.h`, `nstore.c`), `ns_set_digest_class()` calls on canonical sidecar digest nodes (`cbt.c`), `DIGEST_EVERY` / `DIGEST_SHARE` / `REC_SHARE` / `WP1_CSV` controls (`adse.h`, `cost_ctrl.c`, `bench_adse.c`), and `adse_canon_fix`.

**30k-op Smoke Test (`n = 262,144 × 120 B`, `5%` DRAM, `15k warm + 30k ops`, `ycsb-a`, `D = 100`, `REC_SHARE = 0.50`):**

| `digest_share` | Ops/s | Total I/O/op | Data Rd/op | Data Wr/op | Digest Rd/op | Digest Wr/op | Digest DRAM % | Rec DRAM % | Page DRAM % |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `shared` | 3,564 | 1.5122 | 0.8654 | 0.6468 | 0.2296 | 0.2299 | 14.73% | 14.92% | 36.37% |
| `0.0` | 2,764 | 1.5843 | 0.9004 | 0.6838 | 0.3081 | 0.3081 | 0.00% | 14.92% | 36.23% |
| `0.10` | 3,925 | 1.5542 | 0.8856 | 0.6686 | 0.2866 | 0.2867 | 3.36% | 14.92% | 35.95% |
| `0.25` | 3,981 | 1.4986 | 0.8589 | 0.6397 | 0.2465 | 0.2465 | 8.95% | 13.76% | 37.40% |
| `0.50` | 3,496 | 1.3767 | 0.8023 | 0.5744 | 0.1437 | 0.1437 | 17.95% | 9.45% | 41.53% |
| **`pin`** | **5,392** | **1.1220** | **0.6860** | **0.4361** | **0.0000** | **0.0000** | **26.90%** | 5.02% | 46.12% |

*Eliminating digest page I/O cuts total I/O by **-25.8%** (`1.5122 → 1.1220`) and lifts throughput by **+51.3%** (`3,564 → 5,392 ops/s`) on this single workload.*

---

## 4. WP1 Gate A Matrix (`engine/results/wp1_gate_a.csv`)

**Setup:** `n = 262,144 × 120 B`, `5.0%` DRAM (`1,677,721 B`), `8,000` warm + `15,000` ops, `digest_every ∈ {0, 1000, 100}`, `digest_share ∈ {shared, 0.0, 0.25, pin}`, `rec_share ∈ {0.0, 0.50, 0.95}`, **`108` rows, `9` cells, `0` DRAM violations > 1%**.

### Per-Cell Best 3-Way Split vs. Today's Shared Page Cache

| Workload | `B%` | `D` | Best Fixed Split (`digest/rec`) | Best Total I/O/op | Best `shared` I/O/op | Gain vs. `shared` |
|---|---:|---:|---|---:|---:|---:|
| `hotspot` | 5.0 | 0 (off) | **`0.0 / 0.0`** | 0.2326 | 0.2326 | +0.00% |
| `hotspot` | 5.0 | 1,000 | **`0.0 / 0.0`** | 0.2255 | 0.2473 | **+8.82%** |
| `hotspot` | 5.0 | 100 | **`0.0 / 0.0`** | 0.2699 | 0.2484 | -8.64% |
| `ycsb-a` | 5.0 | 0 (off) | `0.25 / 0.50` | 0.7541 | 0.7629 | +1.15% |
| `ycsb-a` | 5.0 | 1,000 | **`pin / 0.95`** | **0.9617** | 1.0608 | **+9.34%** |
| **`ycsb-a`** | **5.0** | **100** | **`pin / 0.95`** | **1.1201** | **1.4127** | **`+20.71%`** |
| `ycsb-c` | 5.0 | 0 (off) | `0.0 / 0.50` | 0.4865 | 0.4865 | +0.00% |
| `ycsb-c` | 5.0 | 1,000 | `0.0 / 0.50` | 0.4865 | 0.4865 | +0.00% |
| `ycsb-c` | 5.0 | 100 | `0.0 / 0.50` | 0.4865 | 0.4865 | +0.00% |

### Worst-Case Regret of Every Fixed Three-Way Split

| Fixed Split (`digest / rec`) | Worst-Case Regret | Worst Cell |
|---|---:|---|
| `0.0 / 0.0` | **+48.75%** | `('ycsb-a', 5.0, 100)` |
| `0.0 / 0.50` | **+77.42%** | `('hotspot', 5.0, 0)` |
| `0.0 / 0.95` | **+77.47%** | `('hotspot', 5.0, 0)` |
| `0.25 / 0.0` | **+60.56%** | `('hotspot', 5.0, 0)` |
| `0.25 / 0.50` | **+156.01%** | `('hotspot', 5.0, 0)` |
| `0.25 / 0.95` | **+158.61%** | `('hotspot', 5.0, 0)` |
| `pin / 0.0` | **+169.51%** | `('hotspot', 5.0, 1000)` |
| `pin / 0.50` | **+254.93%** | `('hotspot', 5.0, 1000)` |
| `pin / 0.95` | **+276.13%** | `('hotspot', 5.0, 1000)` |

### Gate A Verdict
- **Criterion 1** (best digest share varies across workloads / `D`): **PASS** (`['0.0', '0.25', 'pin']`)
- **Criterion 2** (every fixed 3-way split ≥ 15% worse somewhere): **PASS** (`+48.75%` to `+276.13%`)
- **Criterion 3** (best split beats `shared` by ≥ 10% for `D ≤ 1,000`): **PASS** (`max_gain = +20.71%` at `ycsb-a, 5%, D=100`)
- **OVERALL GATE A: PASS — Proceed to WP2 + WP3 (joint paper).**

---

## 5. Related Results on This Branch

| Report | Scope |
|---|---|
| `paper_1_results.md` | Full Paper 1 ADSE engine, 7-way `HotIndex`, RQ1–RQ5, trace-v2, and theory |
| `reports/Paper1_split_controller_results.md` | Two-way miniature-simulation controller (`adse_sim`) dev grid & partial held-out |
| `reports/Paper2_online_zipzip_results.md` | Online frequency-biased Zip-Zip Trees & splay comparisons |
| `reports/Paper3_canonical_storage_results.md` | Canonical B-tree vs. prolly vs. B+-tree NVMe evaluation & sync |
| `reports/Canonical_gates_results.md` | Canonical B-tree gate results |
| `reports/WP1_GateA_results.md` | Detailed WP1 Gate A report |
