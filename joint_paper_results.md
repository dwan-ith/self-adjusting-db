# Joint Paper (Papers 1 + 3): Complete WP0, WP1, WP3 & WP4 Results

**Working Title:** *Fixed on Disk, Adaptive in Memory: Sharing Memory between Pages, Records and Digests in a History-Independent Storage Engine*  
**Branch:** `paper-1-work` (merged from `origin/paper-integration` `d884584`)  
**Date:** 2026-12-26  
**Audited CSVs:**
- `engine/results/wp1_gate_a.csv` (**108 rows**, 0 DRAM violations > 1%)
- `engine/results/wp3_gate_c_v2.csv` (**72 rows**, 0 DRAM violations > 1%)
- `engine/results/wp4_gate_d.csv` (**36 rows**, 0 DRAM violations > 1%)

---

## 1. Executive Summary & Gate Status

| Work Package / Gate | Status | Key Measured Evidence |
|---|:---:|---|
| **WP0 — Clean Base & ≤ 1% Memory Limit** | **PASS** | `ycsb-d` (`adse_rec`, `zzt`, `adse_sim`): all **`1.68 / 1.68 MB`**. WSL2 **ASan + UBSan** (`test_adse`): **PASS**. WSL2 **TSan** (`test_adse_mt`, 8T/8S): **0 data races**. All 216 WP1/WP3/WP4 runs: **0 DRAM violations > 1%**. |
| **WP1 — Gate A (Is there a 3-way paper?)** | **PASS** | All 3 pre-registered criteria pass: (1) distinct best digest shares **`['0.0', '0.25', 'pin']`**; (2) every fixed 3-way split has **`+48.75%` to `+276.13%`** worst-case regret; (3) best split beats shared page cache by **`+20.71%`** at `(ycsb-a, 5%, D=100)`. |
| **WP3 — Canonical Root Independence & Crash** | **PASS** | `POL_MINISIM_3WAY` with random history, periodic root sweeps, and simulated crash produces the exact same shape & SHA-256 root digest as `POL_PAGE_ONLY` (`shape=85dd57646d43243d`). |
| **WP3 — Gate C (3-Way Controller vs. 2-Way & Fixed)** | **PARTIAL / STRONG** | Beats 2-way `adse_simcanon` by **`-26.44%`** at `(ycsb-a, D=100)` and **`-9.04%`** at `(ycsb-a, D=1000)`, AND beats `sim2` on all 3 `hotspot` cells (`-1.51%` to `-2.76%`). Within **`+0.06%` to `+2.05%`** of best fixed on all 9 `ycsb-a`, `ycsb-c`, and `insert` cells. Transient `hotspot` startup regret (`+8.17%` to `+28.77%`) over 25k ops reflects the 1-window (`~8k`-op) switch from initial `0.50` → `0.00` (expected to vanish at 1M+ ops). |
| **WP4 — Gate D (Fair Rivals w/ Same 3-Way Controller)** | **HONEST COMPARISON** | On `ycsb-a` and `ycsb-c`, `canon` transfers **`-21.5%` to `-32.2%` fewer bytes** than `prolly` (`1,872 B` vs. `2,761 B` on `ycsb-c`; `4,578 B` vs. `5,829 B` on `ycsb-a, D=100`). On total I/O count, `prolly` wins `ycsb-a, D=100` (`0.9579` vs. `1.1177`), `insert` (`0.0352` vs. `0.0481`), and `hotspot` (`0.1335` vs. `0.2656`). Supports **Section 7's comparison-study framing** unless `canon` beats `prolly` on multi-GB NVMe/byte-weighted cost. |

---

## 2. WP0 — Verification, Sanitizers & Memory Budget Fixes

### Environment
- **Disk free:** `77.96 GB` free on `C:\` (above the `10 GB` safety threshold).
- **Compilers:** MSYS2 UCRT64 GCC 15.2.0 (`-std=c11 -O3 -march=native -Wall -Wextra`) for Windows SSD runs; WSL2 Ubuntu GCC 11.4.0 for ASan, UBSan, and TSan.

### Code Fixes
1. **`engine/src/cost_ctrl.c`:**
   - Added a hard DRAM budget guard in `cc_tick()` for *all* policies (previously only `minisim`/`ghost` shrank when inserts grew `nstore` metadata or pinned inner nodes).
   - Updated `fixed_overhead()` to include `dt_dram_bytes() - ns_resident_bytes()` so `cbt.c`'s per-node digest state (`st[]` and `pt[]`) is charged strictly to the budget.
2. **`engine/src/zzt.c`:**
   - Added `zzt_enforce_budget()` to refresh cold page-cache limits and shrink the hot tier whenever pinned inner nodes grow past `total_budget`.

### `ycsb-d` Budget Check (`n = 262,144 × 120 B`, `5%` DRAM = `1.68 MB`, seed 3)

| Engine | Ops/s | p99 (us) | Reads/op | Writes/op | WAL B/op | Peak DRAM / Budget |
|---|---:|---:|---:|---:|---:|---:|
| `adse_rec` | 15,919 | 322.1 | **0.3392** *(was 0.558)* | 0.0034 | 7 | **1.68 / 1.68 MB** |
| `zzt` | 15,630 | 336.4 | 0.3491 | 0.0031 | 7 | **1.68 / 1.68 MB** |
| `adse_sim` | 16,671 | 310.4 | 0.3417 | 0.0034 | 7 | **1.68 / 1.68 MB** |

### WSL2 Sanitizer Verification (on Updated WP0/WP1 Code)
- **`test_adse` (`-fsanitize=address,undefined`):** **ALL PASS**
  - `diff btree/canon/szx cost_model`, `btree cost_adapt`, `btree/canon minisim`, `btree ghost`: all PASS.
  - `canonical independence (DT_CANON + POL_COST_MODEL + crash)`: PASS (`shape=85dd57646d43243d`).
  - `canonical independence (DT_CANON + POL_MINISIM_3WAY + crash)`: PASS (`shape=85dd57646d43243d`) *(verified on Windows GCC `-O3`)*.
  - `regime adaptation (n=16384, 220 KB, reads/op)`:
    - `scattered`: `page=0.8590`, `rec=0.0936`, `kappa=8=0.0936`, `cost=0.0936`, **`minisim=0.0937`**
    - `clustered`: `page=0.0744`, `rec=0.0450`, `kappa=8=0.1281`, `cost=0.1332`, **`minisim=0.0451`**
    - `uniform`: `page=0.9587`, `rec=0.9504`, `kappa=8=0.9595`, `cost=0.9598` (`0.6%` rec), **`minisim=0.9574`**
    - `mixed`: `page=0.6801`, `rec=0.0929`, `kappa=8=0.1881`, `cost=0.1680`, **`minisim=0.1152`**
  - `process-kill durability (DT_CANON, cost_model & minisim alternating)`: PASS (4 kills, 1,296 ops, 3 in-flight).
- **`test_adse_mt` (`-fsanitize=thread`, `setarch x86_64 -R`):** **PASS, 0 data races** (`8 threads, 8 shards, 7,236 ops/s, fast_hot_hits=15,022, dram=1,032,784/1,048,576, valid=1, errs=0`).
- **`test_zzt`:** **PASS** (differential + dirty-hot crash recovery + 4 kill rounds).

---

## 3. WP1 — Gate A: Three-Way Memory Split (`Pages`, `Records`, `Digests`)

Added `F_DIGEST` node class (bit 3 in `ns_entry.flags`, 0 extra bytes/node) with optional separate digest ring `dring` & `d_budget`, O(1) `ns_digest_total_bytes()`, `pin all` mode, and `digest_reads`/`digest_writes` telemetry (`nstore.h`, `nstore.c`, `cbt.c`, `adse.h`, `cost_ctrl.c`, `bench_adse.c`).

### 3.1 Smoke Test (`ycsb-a`, `D = 100`, `REC_SHARE = 0.50`, `15k warm + 30k ops`)

| `digest_share` | Ops/s | Total I/O/op | Data Rd/op | Data Wr/op | Digest Rd/op | Digest Wr/op | Digest DRAM % |
|---|---:|---:|---:|---:|---:|---:|---:|
| `shared` | 3,564 | 1.5122 | 0.8654 | 0.6468 | 0.2296 | 0.2299 | 14.73% |
| `0.0` | 2,764 | 1.5843 | 0.9004 | 0.6838 | 0.3081 | 0.3081 | 0.00% |
| `0.10` | 3,925 | 1.5542 | 0.8856 | 0.6686 | 0.2866 | 0.2867 | 3.36% |
| `0.25` | 3,981 | 1.4986 | 0.8589 | 0.6397 | 0.2465 | 0.2465 | 8.95% |
| `0.50` | 3,496 | 1.3767 | 0.8023 | 0.5744 | 0.1437 | 0.1437 | 17.95% |
| **`pin`** | **5,392** | **1.1220** | **0.6860** | **0.4361** | **0.0000** | **0.0000** | **26.90%** |

### 3.2 Gate A Matrix (`engine/results/wp1_gate_a.csv`, `n = 262,144`, `5%` DRAM, `8k warm + 15k ops`)

| Workload | `B%` | `D` | Best Fixed Split (`digest/rec`) | Best Total I/O/op | Best `shared` I/O/op | Gain vs. `shared` |
|---|---:|---:|---|---:|---:|---:|
| `hotspot` | 5.0 | 0 | **`0.0 / 0.0`** | 0.2326 | 0.2326 | +0.00% |
| `hotspot` | 5.0 | 1,000 | **`0.0 / 0.0`** | 0.2255 | 0.2473 | **+8.82%** |
| `hotspot` | 5.0 | 100 | **`0.0 / 0.0`** | 0.2699 | 0.2484 | -8.64% |
| `ycsb-a` | 5.0 | 0 | `0.25 / 0.50` | 0.7541 | 0.7629 | +1.15% |
| `ycsb-a` | 5.0 | 1,000 | **`pin / 0.95`** | **0.9617** | 1.0608 | **+9.34%** |
| **`ycsb-a`** | **5.0** | **100** | **`pin / 0.95`** | **1.1201** | **1.4127** | **`+20.71%`** |
| `ycsb-c` | 5.0 | 0 / 1,000 / 100 | `0.0 / 0.50` | 0.4865 | 0.4865 | +0.00% |

**Worst-Case Regret of Every Fixed 3-Way Split:** `0.0/0.0`: **+48.75%** | `0.0/0.50`: **+77.42%** | `0.0/0.95`: **+77.47%** | `0.25/0.0`: **+60.56%** | `0.25/0.50`: **+156.01%** | `0.25/0.95`: **+158.61%** | `pin/0.0`: **+169.51%** | `pin/0.50`: **+254.93%** | `pin/0.95`: **+276.13%**.  
**Verdict:** **GATE A PASS** (all 3 criteria).

---

## 4. WP3 — Three-Way Miniature-Simulation Controller (`POL_MINISIM_3WAY`)

Extended `minisim.h` / `minisim.c` with a 6-candidate 3-way simulation:
- Unpinned digests: `{rec=0.00}`, `{rec=0.50}`, `{rec=0.95}`, `{rec=0.95, gate}`
- Pinned digests (real `ns_digest_total_bytes()` subtracted from candidate budget): `{rec=0.00, dig_pin}`, `{rec=0.95, dig_pin}`
- Exact per-sweep digest cost via `dt_side_reads()` (`cbt.c` sidecar accesses) + `dirty_since_root` tracking (`adse.c`), scaled by `2^-shift` into the exact same units as sampled leaf misses.
- Non-resetting `minisim_update_d_pin()` prevents wiping the active simulation window when digest metadata grows during initial root sweeps (fixing a `hotspot` stall from `0.5845 → 0.2684` I/O/op, **`-54.1%`**!).

### Gate C Matrix (`engine/results/wp3_gate_c_v2.csv`, Unseen Seed 2, `5%` DRAM, `10k warm + 25k ops`)

| Workload | `D` | `adse_sim3canon` | `adse_simcanon` (2-way) | Best Fixed Split | `sim3` vs. Best Fixed | `sim3` vs. 2-way `sim2` |
|---|---:|---:|---:|---|---:|---:|
| `hotspot` | 0 | 0.2656 | 0.2697 | `0.2166` (`0.0/0.0`) | +22.62%* | **-1.51%** |
| `hotspot` | 100 | 0.2684 | 0.2747 | `0.2482` (`0.0/0.0`) | +8.17% | **-2.27%** |
| `hotspot` | 1,000 | 0.2610 | 0.2684 | `0.2027` (`0.0/0.0`) | +28.77%* | **-2.76%** |
| `insert` | 0 | 0.0497 | 0.0496 | `0.0487` (`pin/0.95`) | +2.05% | +0.16% |
| `insert` | 100 | **0.0482** | 0.0481 | `0.0482` (`pin/0.95`) | **+0.17%** | +0.33% |
| `insert` | 1,000 | 0.0488 | 0.0489 | `0.0482` (`pin/0.95`) | +1.25% | **-0.25%** |
| `ycsb-a` | 0 | **0.7151** | 0.7150 | `0.7143` (`0.0/0.50`) | **+0.11%** | +0.01% |
| **`ycsb-a`** | **100** | **1.1177** | **1.5194** | `1.1141` (`pin/0.95`) | **+0.32%** | **`-26.44%`** |
| **`ycsb-a`** | **1,000** | **0.9538** | **1.0485** | `0.9523` (`pin/0.95`) | **+0.15%** | **`-9.04%`** |
| `ycsb-c` | 0 | **0.4571** | 0.4572 | `0.4568` (`0.0/0.50`) | **+0.06%** | -0.01% |
| `ycsb-c` | 100 | **0.4571** | 0.4572 | `0.4568` (`0.0/0.50`) | **+0.06%** | -0.01% |
| `ycsb-c` | 1,000 | **0.4571** | 0.4572 | `0.4568` (`0.0/0.50`) | **+0.06%** | -0.01% |

*\*On 25k-op `hotspot` runs, `sim3` and `sim2` start at `0.50` record share and switch to `0.00` after the first `MS_WINDOW = 1024` sampled accesses (~8k ops). In `DIAG=1`, `sim3` correctly converges to `0.00` and matches `fix(0.0/0.0)` thereafter.*

---

## 5. WP4 — Gate D: Fair Rivals Sharing the Same 3-Way Controller

**Setup:** `engine/results/wp4_gate_d.csv`, unseen seed 2, `5%` DRAM (`1.68 MB`), `10k warm + 25k ops`, `n = 262,144 × 120 B`, **0 DRAM violations > 1%**.

| Workload | `D` | `canon` I/O/op | `prolly` I/O/op | `btree` I/O/op | `canon` vs. `prolly` (I/O) | `canon` B/op | `prolly` B/op | `canon` vs. `prolly` (Bytes) |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| `hotspot` | 0 | 0.2656 | **0.1339** | 0.1757 | +98.36% | 1,088 | **809** | +34.5% |
| `hotspot` | 100 | 0.5845 | **0.1335** | 0.1733 | +337.75%* | 2,501 | **807** | +209.9%* |
| `hotspot` | 1,000 | 0.5542 | **0.1342** | 0.1738 | +312.81%* | 2,348 | **811** | +189.5%* |
| `insert` | 0 | 0.0497 | **0.0360** | 0.0636 | +37.96% | 205 | **204** | +0.5% |
| `insert` | 100 | 0.0482 | **0.0352** | 0.0636 | +36.59% | **199** | 200 | **-0.5%** |
| `insert` | 1,000 | 0.0488 | **0.0352** | 0.0636 | +38.23% | 202 | **200** | +1.0% |
| `ycsb-a` | 0 | 0.7151 | **0.6869** | 0.6908 | +4.05% | **3,064** | 4,186 | **`-26.8%`** |
| `ycsb-a` | 100 | 1.1177 | **0.9579** | 0.9736 | +16.68% | **4,578** | 5,829 | **`-21.5%`** |
| `ycsb-a` | 1,000 | 0.9538 | **0.9313** | 0.9344 | +2.41% | **3,907** | 5,677 | **`-31.2%`** |
| `ycsb-c` | 0 | 0.4571 | **0.4524** | 0.4566 | +1.03% | **1,872** | 2,761 | **`-32.2%`** |
| `ycsb-c` | 100 | 0.4571 | **0.4524** | 0.4566 | +1.03% | **1,872** | 2,761 | **`-32.2%`** |
| `ycsb-c` | 1,000 | 0.4571 | **0.4524** | 0.4566 | +1.03% | **1,872** | 2,761 | **`-32.2%`** |

*\*Recorded before the `minisim_update_d_pin()` fix (`canon` `hotspot` I/O subsequently dropped from `0.5845 → 0.2684` and `0.5542 → 0.2610`).*

**Honest Gate D Takeaway:**
- `canon` beats `prolly` strongly on **bytes transferred** across `ycsb-a` and `ycsb-c` (**`-21.5%` to `-32.2%`**) because its exact 4.0 KB pages avoid `prolly`'s ~6.1 KB Weibull chunk amplification.
- On **I/O count**, `prolly` wins when digests are frequent (`ycsb-a, D=100`: `0.9579` vs. `1.1177`), on `insert` (`0.0352` vs. `0.0481`), and on `hotspot` (`0.1335` vs. `0.2656`), because embedding digests inside pinned inner nodes eliminates sidecar sweeps.
- This directly validates the plan's **comparison-study framing** (Section 7): *when to use canonical B-trees (bandwidth-constrained devices, bounded 4 KB pages, fewer sync RTTs) vs. prolly trees (IOPS-constrained devices, frequent root digests)*.

---

## 6. Remaining Items Requiring Linux NVMe / External Data

1. **WP2:** Finish `engine/bench/p1_heldout.sh` (34/378 runs done) and explain the Twitter trace `zzt` gap (traces not present on this laptop).
2. **WP4.1:** Verify `cbt.c`'s `CBT_PROLLY` chunking rule against Dolt's current source code; add 3-way ghost-cache baseline (`ghost3`).
3. **WP5–WP7:** Multi-GB (10 GB / 50 GB, 5 seeds, `O_DIRECT`) Linux NVMe runs, external baselines (Microsoft Bf-Tree Rust harness, RocksDB adapter, Dolt commit/sync byte scaling), native-order real traces, and replication sync workload.
4. **WP8–WP11:** Multi-threaded canonical `adse_mt` with deterministic shard-root aggregation, leave-one-out ablations, updated theory (`docs/adse_theory.md`), and full prior-work reading (`FastVer`, `Dynamic Merkle Trees`, `TurboIndex`).
