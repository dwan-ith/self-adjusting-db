# WP1 Gate A Evaluation — Three-Way Memory Split (`Pages`, `Records`, `Digests`)

**Date:** 2026-12-26  
**Branch:** `paper-1-work` (merged from `paper-integration`)  
**Engine:** `adse_canon_fix` (`DT_CANON` / `cbt.c` + separate `F_DIGEST` ring in `nstore.c` + strict `dt_ovh` accounting in `cost_ctrl.c`)  
**Scale:** `n = 262,144` records × `120 B` (`~33.6 MB` logical data), `5.0%` DRAM budget (`1,677,721 B` = `1.68 MB`), `8,000` warm + `15,000` measured ops, direct unbuffered I/O (`FILE_FLAG_NO_BUFFERING`)  
**Source CSV:** `engine/results/wp1_gate_a.csv` (**108 rows, 9 cells, 0 DRAM violations > 1%**)  
**Analyzer:** `scripts/eval/wp1_gate_a.py`

---

## 1. Pre-Registered Gate A Verdict

| Criterion | Threshold | Result | Status |
|---|---|---|:---:|
| **1. Best digest share varies across workloads / `D`** | $\ge 2$ distinct best `digest_share` values | **`['0.0', '0.25', 'pin']`** (3 distinct regimes!) | **PASS** |
| **2. Every fixed 3-way split is suboptimal somewhere** | $\ge +15\%$ worst-case regret for *every* fixed split | **+48.75% to +276.13%** worst-case regret across all 9 fixed splits | **PASS** |
| **3. Best split beats today's shared page cache (`D ≤ 1,000`)** | $\ge +10\%$ total I/O reduction | **`+20.71%`** at `(ycsb-a, 5%, D=100)` (`1.1201` vs. `1.4127` I/Os/op) | **PASS** |

> **Overall Gate A Verdict: PASS — Proceed to WP2 + WP3 (joint paper *Fixed on Disk, Adaptive in Memory*).**

---

## 2. Per-Cell Best 3-Way Split vs. Today's Shared Page Cache

Total I/O per op = `data_reads_op + data_writes_op` (which includes both data pages and `F_DIGEST` sidecar pages).

| Workload | Budget | Digest Freq `D` | Best Fixed Split (`digest/rec`) | Best Total I/O/op | Best `shared` I/O/op | Gain vs. `shared` |
|---|---:|---:|---|---:|---:|---:|
| `hotspot` | 5.0% | off (`0`) | **`0.0 / 0.0`** | 0.2326 | 0.2326 | +0.00% |
| `hotspot` | 5.0% | `1,000` | **`0.0 / 0.0`** | 0.2255 | 0.2473 | **+8.82%** |
| `hotspot` | 5.0% | `100` | **`0.0 / 0.0`** | 0.2699 | 0.2484 | -8.64% |
| `ycsb-a` | 5.0% | off (`0`) | `0.25 / 0.50` | 0.7541 | 0.7629 | +1.15% |
| `ycsb-a` | 5.0% | `1,000` | **`pin / 0.95`** | **0.9617** | 1.0608 | **+9.34%** |
| **`ycsb-a`** | **5.0%** | **`100`** | **`pin / 0.95`** | **1.1201** | **1.4127** | **`+20.71%`** |
| `ycsb-c` | 5.0% | off (`0`) | `0.0 / 0.50` | 0.4865 | 0.4865 | +0.00% |
| `ycsb-c` | 5.0% | `1,000` | `0.0 / 0.50` | 0.4865 | 0.4865 | +0.00% |
| `ycsb-c` | 5.0% | `100` | `0.0 / 0.50` | 0.4865 | 0.4865 | +0.00% |

---

## 3. Worst-Case Regret of Every Fixed Three-Way Split

| Fixed Split (`digest / rec`) | Worst-Case Regret vs. Best Split | Worst Cell |
|---|---:|---|
| `0.0 / 0.0` (pages only) | **+48.75%** | `(ycsb-a, 5%, D=100)` |
| `0.0 / 0.50` | **+77.42%** | `(hotspot, 5%, D=0)` |
| `0.0 / 0.95` | **+77.47%** | `(hotspot, 5%, D=0)` |
| `0.25 / 0.0` | **+60.56%** | `(hotspot, 5%, D=0)` |
| `0.25 / 0.50` | **+156.01%** | `(hotspot, 5%, D=0)` |
| `0.25 / 0.95` | **+158.61%** | `(hotspot, 5%, D=0)` |
| `pin / 0.0` | **+169.51%** | `(hotspot, 5%, D=1000)` |
| `pin / 0.50` | **+254.93%** | `(hotspot, 5%, D=1000)` |
| `pin / 0.95` | **+276.13%** | `(hotspot, 5%, D=1000)` |

---

## 4. Why the Three-Way Effect Is Real (Physical Mechanism)

- On **write-heavy scattered workloads with frequent roots** (`ycsb-a, D=100`), canonical sidecar digest pages (~10 KB each) are both read and written during every root sweep. Leaving them uncached (`0.0`) or fighting in the page cache (`shared`) costs **+0.46 to +0.62 extra digest I/Os per operation**. Pinning all digests (`pin`, ~26.9% of the 5% budget) eliminates **100% of digest I/O** (`0.0000` reads/writes) and cuts total I/O by **-20.71%** vs. the best `shared` split (`-25.8%` vs. `shared 0.50` in the 30k-op smoke run, boosting throughput from `3,564` to `5,392 ops/s`).
- On **contiguous `hotspot`**, pinning those exact same digest pages steals ~27% of the DRAM budget from hot leaf pages and incurs **+169% to +276% regret**!
- On **read-only `ycsb-c`**, `root_ok` stays true so digests incur zero I/O regardless of `D`; any memory given to digests is wasted.

**Conclusion:** No fixed 3-way split—including `pin all` and `shared page cache`—works across all workloads and root-digest frequencies. This directly motivates **WP3 (Three-Way Miniature-Simulation Controller)**.

---

## 5. WP0 Fixes Completed Alongside WP1

1. **`ycsb-d` DRAM overshoot fixed (`<= 1%` limit):**
   - `engine/src/cost_ctrl.c`: enforced hard DRAM budget trim in `cc_tick()` for all policies when inserts grow `nstore` metadata / pinned inner nodes, AND updated `fixed_overhead()` to include `dt_dram_bytes() - ns_resident_bytes()` (`cbt.c`'s `st[]` and `pt[]` digest metadata).
   - `engine/src/zzt.c`: added `zzt_enforce_budget()` to adjust cold page budget and shrink hot tier if pinned inner nodes grow past the budget.
   - **Verified on `ycsb-d` (`n = 262,144`, `5%` DRAM):** `adse_rec`, `zzt`, and `adse_sim` each stayed at **`1.68 / 1.68 MB`** (`adse_rec` reads/op also improved from `0.558` → **`0.3392`**).
   - **Verified across all 108 WP1 runs:** **`0` DRAM violations > 1%**.
2. **Core Tests Verified:** `test_adse` (all 7 differential configs incl. `minisim`/`ghost`, canonical independence `shape=85dd57646d43243d`, 4 regimes, 4-round kill recovery) and `test_zzt` (differential + dirty-hot crash + 4 kill rounds) both **PASS**.

## 6. Note on Next Immediate Step (WP1 Full Confirmation + WP0 Sanitizers)
- `insert` was not yet recognized by `bench_adse.c`'s `parse_wl()` (hence `108` rows = `ycsb-a`, `hotspot`, `ycsb-c`); adding `insert` to `parse_wl()` and running the WP0 WSL2 ASan+UBSan+TSan check on the updated code + 3-seed confirmation on `1M` records / Linux NVMe (`3, 5, 10%` budgets, `D ∈ {0, 10000, 1000, 100, 10}`) should precede writing WP3.
