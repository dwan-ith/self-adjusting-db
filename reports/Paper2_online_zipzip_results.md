# Paper 2: Online Frequency-Biased Zip-Zip Trees — Experimental Evaluation & Methodology Report

**Date:** December 2026  
**Target Venues:** Algorithms & Experimental Algorithmics (ACM TALG, Algorithmica, ACM JEA; conference track: ESA, ALENEX, SPAA)  
**Companion Theory Document:** [`docs/paper2_theory.md`](../docs/paper2_theory.md)  
**Core Implementations:** [`engine/src/zz_fast.c`](../engine/src/zz_fast.c) (32 B two-rank `(r1, r2)` Zip-Zip Tree), [`engine/src/bzz.c`](../engine/src/bzz.c) (rank-banded blocked randomized tree)

---

## 1. Hardware, Compiler, and Experimental Rigor

| Parameter | Configuration |
|---|---|
| CPU | Intel Core Ultra 7 155H — 16 physical cores / 22 logical CPUs (`cpu0–11`: 6 P-cores with HT, 4.5–4.8 GHz; `cpu12–19`: 8 E-cores, 3.8 GHz; `cpu20–21`: 2 LP-E cores, 2.5 GHz) |
| Caches & Memory | L1d 544 KiB (14×), L2 18 MiB (9×), L3 24 MiB shared; 30 GiB RAM |
| OS & Compiler | Linux (Ubuntu), `gcc 15.2.0` (`-std=c11 -O3 -march=native -Wall -Wextra`, 0 warnings) |
| CPU Pinning | Single-threaded suites pinned to 4.8 GHz P-core (`taskset -c 2`); concurrent suite pinned to the 6 homogeneous P-cores (`taskset -c 0-11`, zero E-core spillover) |
| Frequency Governor | `powersave` (unmodified system default — **explicitly noted as a source of wider 95% CIs on `uniform`/`hotspot`**; for camera-ready plots, lock to `performance` governor if root access is available) |
| Thread Safety Audit | Full concurrent suite verified under `gcc -fsanitize=thread` (**0 data-race warnings** across all 6 structures) |

### Methodological Fixes Applied Before Running These Benchmarks
1. **Unbiased geometric skip sampling (`zz_fast.c`):** Replaced deterministic `(lookups & sample_mask) == 0` with i.i.d. `Geom(2^-s)` skip intervals backed by a 64-bit bit buffer (Theorem 1 in `docs/paper2_theory.md`), eliminating the 7-of-8 periodic phase blind spot.
2. **Complete restructuring accounting (`bench_trackA.c`, `bench_paper2_ablation.c`):** Reports promotions (`promos%`), demotions (`demots%`), and their sum (`tot_rst%`) separately for both `zzf` and `bzz`.
3. **Honest `bz_sweep` schedule:** Removed the earlier `sweep_period = 2n`/`4n` suppression that prevented `bz_sweep` from landing in the steady-state window; `bzz_learned` now runs at its real default `sweep_period = n` with `ops = 2n` (one sweep in warmup, one in steady state).
4. **Concurrent benchmark integrity (`bench_concurrent_trackA.c`, `art.c`):**
   - Eliminated double sampling (`1/64 × 1/8 = 1/512`) and the 64× slowed decay clock by introducing `zzf_observe_sampled(t, key, elapsed_ops)` with per-thread geometric skip `Geom(1/64)`.
   - Scoped seqlock bumps strictly to `rerank()` via `on_mutate_begin`/`on_mutate_end` hooks (counter-only samples and decay scans never abort readers), paired with Boehm-2012 acquire/release fences and relaxed atomic loads/stores on `root`/`left`/`right`/`key`/`val`.
   - Fixed a TSan-detected data race in `art_find` (which incremented shared `g_art.lookups`/`g_art.visited` from all threads) by adding pure read-only `art_find_ptr_ro`.
   - Rebuilds a clean isolated structure for every `(workload, write_pct, rep, threads)` cell, warms up `zzf_olc_learn` on an **independent** trace, and uses strided thread indexing so all threads experience the same shifting `hotspot` phase simultaneously.
5. **Verified baseline formulas (`bench_paper2_ablation.c`):** Implemented Seidel–Aragon (1996) randomized weighted treap, Chen et al. (ICML 2025) composite-priority treap (`-floor(log2(log2(1/p))) + U(0,1)`), Fu et al. (ICLR 2025) learning-augmented skip-list (`max(0, 1+floor(log2(n*p))) + Geom(1/2)`), and an explicitly named `skiplist_morris` (online Morris-biased skip-list, NOT mislabeled as Aksenov et al.'s Splay-List). Static offline oracle weights are computed strictly over the measured steady-state window.

---

## 2. Experiment 1 — Periodic Sampling Bias Probe (Fixed vs. Original)

Source: [`engine/results/paper2_sampling_probe.csv`](../engine/results/paper2_sampling_probe.csv) vs. [`reports/zipzip_sampling_probe.csv`](zipzip_sampling_probe.csv) (`n = 65,536`, 1 hot key at 12.5% periodic cadence across all 8 phase alignments, 10 seeds each = 160 runs).

| Hot-Key Position | Static Zip-Zip (visits ± 95% CI) | Original Deterministic Stride (`& 7`) | **Fixed Geometric Skip (`Geom(1/8)`)** | Avg Promos | Avg Demots |
|---:|---:|---:|---:|---:|---:|
| 1 | 20.701 ± 0.710 | 20.769 *(missed)* | **18.559 ± 0.693** | 1.70 | 0.70 |
| 2 | 20.701 ± 0.710 | 20.769 *(missed)* | **18.727 ± 0.678** | 1.50 | 0.80 |
| 3 | 20.701 ± 0.710 | 20.769 *(missed)* | **18.761 ± 0.699** | 2.00 | 0.70 |
| 4 | 20.701 ± 0.710 | 20.769 *(missed)* | **18.727 ± 0.683** | 1.10 | 1.00 |
| 5 | 20.701 ± 0.710 | 20.769 *(missed)* | **18.780 ± 0.700** | 1.30 | 0.80 |
| 6 | 20.701 ± 0.710 | 20.769 *(missed)* | **18.716 ± 0.697** | 1.60 | 1.00 |
| 7 | 20.701 ± 0.710 | 20.769 *(missed)* | **18.729 ± 0.688** | 1.70 | 0.70 |
| 8 | 20.701 ± 0.710 | 18.205 | **18.734 ± 0.685** | 1.30 | 1.00 |

**Result:** Every phase alignment now detects and promotes the hot key identically (18.56–18.78 visits vs. 20.701 static, zero phase dependence), confirming Theorem 1.

---

## 3. Experiment 2 — Full Single-Threaded Lookup Suite (`n = 2^20`, 5 Seeds)

Setup: `n = 2^20 = 1,048,576`, `ops = 2n = 2,097,152` (steady-state = last `1,048,576` ops), 5 seeds, pinned to `cpu2`. Mean ± 95% $t$-CI.

### 3A. Dense Keys (`0..n-1`) — [`engine/results/paper2_lookup_dense.csv`](../engine/results/paper2_lookup_dense.csv)

| Structure | `uniform` (ns / vis) | `zipf0.99` (ns / vis) | `zipf1.2` (ns / vis) | `hotspot` (ns / vis) | `zipf0.99` (promo / demot / tot%) | `zipf1.2` (promo / demot / tot%) |
|---|---:|---:|---:|---:|---:|---:|
| `zzf_zip` (`r2=0`) | 625.4 ± 100.4 / 28.22 | 526.1 ± 19.6 / 27.74 | 351.3 ± 8.4 / 28.89 | 582.3 ± 91.9 / 27.68 | 0 / 0 / 0% | 0 / 0 / 0% |
| `zzf_zipzip` (2-rank) | 539.3 ± 90.3 / 26.38 | 483.4 ± 9.6 / 25.50 | 326.7 ± 8.0 / 26.35 | 563.0 ± 144.4 / 25.82 | 0 / 0 / 0% | 0 / 0 / 0% |
| `zzf_oracle` (static) | 533.0 ± 120.3 / 25.64 | 296.6 ± 11.4 / 17.00 | 153.6 ± 7.4 / 11.23 | 329.1 ± 11.4 / 22.01 | 0 / 0 / 0% | 0 / 0 / 0% |
| **`zzf_learned`** | 578.2 ± 124.6 / 26.41 | **392.8 ± 24.6 / 19.49** | **207.1 ± 7.5 / 14.09** | 552.8 ± 101.5 / 25.23 | **0.543 / 0.098 / 0.641%** | **0.256 / 0.044 / 0.300%** |
| `bzz` (plain, `b=5`) | 275.3 ± 23.2 / 4.37 | 224.5 ± 3.7 / 4.36 | 137.8 ± 3.6 / 4.37 | 251.7 ± 8.8 / 4.36 | 0 / 0 / 0% | 0 / 0 / 0% |
| `bzz_oracle` | 277.8 ± 17.9 / 4.74 | **172.5 ± 3.5 / 3.48** | **91.3 ± 2.2 / 2.81** | **197.0 ± 4.0 / 4.51** | 0 / 0 / 0% | 0 / 0 / 0% |
| `bzz_learned` (`sw=n`) | 311.3 ± 24.6 / 4.38 | 236.6 ± 7.3 / 3.82 | 142.0 ± 4.6 / 3.18 | 283.4 ± 4.6 / 4.34 | 0.182 / 0.176 / 0.358% | 0.075 / 0.070 / 0.146% |
| `btree` (order 64) | 228.1 ± 17.2 / 5.00 | 189.8 ± 4.3 / 5.00 | 114.1 ± 0.9 / 5.00 | 222.8 ± 5.8 / 5.00 | 0% | 0% |
| `art` (radix trie) | 81.2 ± 16.3 / 4.00 | 66.7 ± 4.1 / 4.00 | 38.6 ± 0.9 / 4.00 | 48.3 ± 0.6 / 4.00 | 0% | 0% |
| `splay` | 884.4 ± 115.8 / 27.07 | 360.0 ± 14.6 / 17.40 | 138.6 ± 4.1 / 10.23 | 305.4 ± 9.3 / 19.07 | 99.305 / 0 / 99.305% | 95.030 / 0 / 95.030% |

### 3B. Sparse 64-Bit Hashed Keys (`splitmix64`) — [`engine/results/paper2_lookup_sparse64.csv`](../engine/results/paper2_lookup_sparse64.csv)

| Structure | `uniform` (ns / vis) | `zipf0.99` (ns / vis) | `zipf1.2` (ns / vis) | `hotspot` (ns / vis) |
|---|---:|---:|---:|---:|
| `zzf_zip` | 729.9 ± 28.6 / 27.62 | 660.9 ± 14.5 / 27.43 | 413.5 ± 14.1 / 28.60 | 616.1 ± 209.7 / 28.09 |
| `zzf_zipzip` | 633.9 ± 21.0 / 25.99 | 581.1 ± 13.5 / 25.51 | 395.9 ± 10.4 / 26.82 | 524.4 ± 101.3 / 26.10 |
| `zzf_oracle` | 603.4 ± 68.6 / 25.55 | 363.6 ± 10.0 / 17.18 | 183.9 ± 5.8 / 11.46 | 342.2 ± 44.3 / 22.24 |
| **`zzf_learned`** | 678.3 ± 82.3 / 25.93 | **497.8 ± 71.5 / 19.46** | **252.7 ± 19.2 / 13.99** | 508.7 ± 97.9 / 25.73 |
| `bzz` (plain) | 318.1 ± 26.0 / 4.36 | 261.9 ± 18.0 / 4.37 | 158.6 ± 6.6 / 4.37 | 250.0 ± 17.9 / 4.36 |
| `bzz_oracle` | 322.1 ± 26.1 / 4.74 | **197.2 ± 9.2 / 3.48** | **105.8 ± 4.5 / 2.81** | **207.0 ± 11.6 / 4.51** |
| `bzz_learned` (`sw=n`) | 353.1 ± 34.5 / 4.37 | 270.3 ± 17.7 / 3.82 | 159.7 ± 9.4 / 3.17 | 287.4 ± 36.1 / 4.34 |
| `btree` | 274.2 ± 38.8 / 5.00 | 217.5 ± 5.9 / 5.00 | 132.0 ± 9.6 / 5.00 | 224.2 ± 33.2 / 5.00 |
| `art` | 98.1 ± 20.6 / 4.06 | 75.1 ± 1.0 / 4.05 | 52.6 ± 6.4 / 4.08 | 56.0 ± 6.0 / 4.06 |
| `splay` | 1091.8 ± 270.9 / 27.07 | 423.5 ± 18.5 / 17.41 | 170.6 ± 25.1 / 10.24 | 300.1 ± 38.1 / 19.06 |

### Key Takeaways (Experiment 2)
- **On one thread, a plain splay tree is faster than `zzf_learned` on every skewed workload.** Its search paths are shorter (it adapts on every access), which outweighs its rotations:

  | Steady-state ns | `zipf0.99` | `zipf1.2` | `hotspot` | `uniform` |
  |---|---:|---:|---:|---:|
  | dense: `splay` | **360.0** | **138.6** | **305.4** | 884.4 |
  | dense: `zzf_learned` | 392.8 | 207.1 | 552.8 | **578.2** |
  | sparse64: `splay` | **423.5** | **170.6** | **300.1** | 1091.8 |
  | sparse64: `zzf_learned` | 497.8 | 252.7 | 508.7 | **678.3** |

  `zzf_learned` is 9-81% slower than splay on dense skewed keys and 18-70% slower on sparse ones (the sparse `zipf0.99` confidence intervals overlap); it wins only on `uniform`. Experiment 3 shows the same order. We therefore do **not** claim a single-threaded latency win over splay trees. What the online tree offers is 155-317x fewer restructurings, which matters when readers run concurrently (Experiment 6).
- **The blocked variant `bzz_learned` does compete with splay on one thread:** faster on `zipf0.99` (236.6 vs 360.0 ns) and `hotspot` (283.4 vs 305.4), equal within noise on `zipf1.2` (142.0 vs 138.6), all dense. It still trails `btree` and `art` everywhere.
- **`r2` tie-break works cleanly:** `zzf_zipzip` cuts visits by **6.5%–8.8%** (dense) and **5.9%–7.1%** (sparse64) over `zzf_zip` (`r2 = 0`).
- **Online learning captures 70.7%–83.5% of static-oracle visit gain on stationary skew:**
  - `zipf0.99`: **70.7%** (dense) / **72.7%** (sparse64) of `(D_zipzip - D_oracle)` with **0.641%** total restructures (155× fewer than Splay).
  - `zipf1.2`: **81.1%** (dense) / **83.5%** (sparse64) of `(D_zipzip - D_oracle)` with **0.300%** total restructures (317× fewer than Splay).
- **Honest weakness on shifting `hotspot`:** With fixed `half_life = n`, `zzf_learned` captures only **15.5%** (dense) / **9.6%** (sparse64) of the static-oracle gain while restructuring on **3.423%** of lookups (2.875% promos + 0.548% demots).
- **Blocked oracle beats `btree` across all skewed workloads** (`-9.1%` to `-20.0%` latency), while honest `bzz_learned` (`sweep_period = n`) lags `bzz_oracle` by 50–64 ns — decomposed in Experiment 3.
- **Subtle uniform-oracle observation:** On `uniform`, `bzz_oracle` visits `4.74` nodes vs. plain `bzz` `4.37` because finite-sample Poisson(`1`) counts (`count >= 2`) over `n` lookups inject noisy bias; `zzf_learned`/`bzz_learned`'s `slack` gate prevents this overfitting (`4.38` visits).

---

## 4. Experiment 3 — Symmetric 4-Stage Oracle-Gap Decomposition & Published Baselines (`n = 2^20`, 5 Seeds)

Source: [`engine/results/paper2_ablation.csv`](../engine/results/paper2_ablation.csv) (`n = 2^20`, `ops = 2n`, 5 seeds, pinned `cpu2`). Mean ± 95% $t$-CI.

| Variant | `uniform` (ns / vis) | `zipf0.99` (ns / vis) | `zipf1.2` (ns / vis) | `hotspot` (ns / vis) | `zipf1.2` tot_rst% |
|---|---:|---:|---:|---:|---:|
| **`zzf_oracle_ro`** | 533.5 ± 9.0 / 25.40 | 252.9 ± 5.8 / 17.35 | 117.3 ± 3.3 / 11.57 | 293.2 ± 6.4 / 21.14 | 0.000% |
| **`zzf_morris_frz`** *(RO)* | 564.7 ± 7.0 / 25.71 | 310.3 ± 7.7 / 19.46 | 149.9 ± 5.7 / 14.19 | 460.5 ± 5.3 / 25.76 | 0.000% |
| **`zzf_online_norst`** | 501.6 ± 13.3 / 25.71 | 313.3 ± 8.9 / 19.46 | 177.9 ± 12.9 / 14.19 | 424.8 ± 4.0 / 25.76 | 0.000% |
| **`zzf_online_full`** | 505.7 ± 12.5 / 25.71 | 314.7 ± 14.6 / 19.22 | 178.5 ± 16.9 / 13.97 | 423.1 ± 9.8 / 25.10 | **0.302%** |
| **`bzz_oracle_ro`** | 271.1 ± 7.9 / 4.33 | **148.0 ± 2.6 / 3.46** | **81.2 ± 5.9 / 2.57** | **175.6 ± 2.0 / 4.11** | 0.000% |
| **`bzz_morris_frz`** *(RO)* | 263.0 ± 3.0 / 4.36 | 180.0 ± 2.8 / 3.91 | 108.7 ± 6.3 / 3.27 | 224.6 ± 1.9 / 4.36 | 0.000% |
| **`bzz_online_norst`** | 272.5 ± 2.3 / 4.36 | 191.4 ± 1.5 / 3.91 | 111.4 ± 3.8 / 3.27 | 235.8 ± 4.6 / 4.36 | 0.000% |
| **`bzz_online_full`** | 296.5 ± 3.6 / 4.36 | 208.1 ± 5.9 / 3.82 | 125.1 ± 5.7 / 3.12 | 249.2 ± 2.0 / 4.34 | **0.145%** |
| `btree` (order 64) | 223.4 ± 3.6 / 5.00 | 164.7 ± 3.5 / 5.00 | 101.5 ± 2.1 / 5.00 | 195.4 ± 3.1 / 5.00 | 0.000% |
| `splay` | 793.8 ± 14.6 / 27.07 | 294.2 ± 7.2 / 17.39 | 124.1 ± 8.6 / 10.34 | 271.4 ± 6.0 / 19.09 | 95.058% |
| `seidel_treap_ora` *(1996)* | 618.0 ± 88.5 / 25.00 | 241.3 ± 4.1 / 17.23 | 108.7 ± 8.9 / 11.22 | 282.0 ± 5.1 / 21.31 | 0.000% |
| `chen_treap_ora` *(ICML '25)* | 682.4 ± 97.8 / 25.88 | 284.7 ± 10.5 / 16.85 | 114.0 ± 3.7 / **9.84** | 263.6 ± 4.2 / 20.35 | 0.000% |
| `fu_skiplist_ora` *(ICLR '25)* | 758.3 ± 20.0 / 19.56 | 538.6 ± 13.1 / 19.27 | 324.3 ± 7.6 / 19.63 | 615.4 ± 16.7 / 19.20 | 0.000% |
| `skiplist_morris` *(online)* | 719.7 ± 36.5 / 20.05 | 535.0 ± 11.4 / 20.10 | 320.5 ± 15.3 / 20.04 | 627.2 ± 7.7 / 19.99 | 0.244% |

### Scientific Findings from the 4-Stage Decomposition
1. **Where the `bzz_oracle` → `bzz_online_full` gap actually comes from:**
   - On `zipf1.2` (total gap **+43.9 ns**): **+27.5 ns (62.6%)** is **Morris estimation error + slack** (`oracle_ro` 81.2 → `morris_frz` 108.7 ns, visits 2.57 → 3.27); **+2.7 ns (6.2%)** is online RNG/counter writes (`108.7 → 111.4 ns`); **+13.7 ns (31.2%)** is the stop-the-world `bz_sweep` + restructuring (`111.4 → 125.1 ns`).
   - On `zipf0.99` (total gap **+60.1 ns**): **+32.0 ns (53.2%)** estimation error; **+11.4 ns (19.0%)** RNG/counter writes; **+16.7 ns (27.8%)** `bz_sweep` + restructuring.
   - **Actionable implication:** Replacing base-$2^{1/4}$ Morris counters with a lower-variance estimator (or tighter `slack`) and making `bz_sweep` incremental (like `zz_fast`) would reclaim ~90% of the gap to `bzz_oracle`, bringing online `bzz` below `btree` on skewed workloads.
2. **Incremental `O(1)` restructuring in `zz_fast` costs ~0.6–1.4 ns/op:** Compare `zzf_online_norst` vs. `zzf_online_full` on `zipf0.99` (`313.3 → 314.7 ns`) and `zipf1.2` (`177.9 → 178.5 ns`).
3. **Microarchitectural codegen caveat (verified via `objdump -d`):** On LLC-miss-bound `uniform` and `hotspot`, `zzf_morris_frz` (calling `zzf_find_ro`) is ~35–60 ns slower than `zzf_online_norst` (calling `zzf_find`) despite identical node visits (`25.71` / `25.76`). Disassembly shows GCC 15 `-O3` emits a 16-byte-aligned symmetric loop for `zzf_find`, whereas `zzf_find_ro` emits an unaligned loop with an extra unconditional `jmp` on every left branch. Accordingly, `oracle_ro` vs. `morris_frz` is strictly valid (both call `zzf_find_ro`), and `online_norst` vs. `online_full` is strictly valid (both call `zzf_find`).
4. **Published baselines:**
   - **Vs. Treaps:** Compact 32 B `zzf_oracle_ro` beats Seidel–Aragon and Chen et al. on `uniform` (**533.5** vs. 618.0 / 682.4 ns) and beats Chen et al. on `zipf0.99` (**252.9** vs. 284.7 ns). Chen et al.'s double-log composite priority achieves the lowest binary node visits on `zipf1.2` (**9.84** vs. 11.22 / 11.57).
   - **Vs. Skip-Lists:** Online `zzf_online_full` outperforms **even the offline Fu et al. (ICLR '25) skip-list oracle** by **1.71×–1.82×** on `zipf0.99`/`zipf1.2` (314.7 vs. 538.6 ns; 178.5 vs. 324.3 ns) and outperforms `skiplist_morris` by **1.70×–1.80×**, confirming the cache-layout advantage of fixed 32 B arena nodes over variable-height skip-list towers.

---

## 5. Experiment 4 — Parameter Sensitivity Sweep (`n = 2^20`, seed=1)

Source: [`engine/results/paper2_sweep.csv`](../engine/results/paper2_sweep.csv).

- **`zzf_learned` (`half_life` × `decay_steps`):**
  - Shorter half-life (`n/8` vs. `n/1`, `d=2`) cuts `zipf0.99` visits `19.14 → 18.25` (292.1 ns, `0.263%` tot_rst) and `zipf1.2` visits `14.18 → 12.77` (155.9 ns, `0.151%` tot_rst), while on `hotspot` `n/4, d=2` improves latency `433.9 → 414.7 ns` (25.08 vs. 25.88 visits).
  - Increasing `decay_steps` (`2 → 8 → 32`) monotonically increases demotions and total restructures (`0.648% → 1.046% → 1.323%` on `zipf0.99`; `3.520% → 5.242% → 5.249%` on `hotspot`) with small latency penalty and minimal visit improvement on 250k-op hotspot phases (because Morris accumulation lag, not demotion lag, is the primary bottleneck on short phases).
- **`bzz_learned` (`band` × `sample_shift`):**
  - Larger `band` (`b=6`, ~63 keys/node) reduces latency on `zipf0.99` (`205.8 → 185.3 ns` at `s=5`), `zipf1.2` (`122.1 → 114.4 ns`), and `hotspot` (`255.6 → 226.2 ns` at `s=3`) with 2× fewer restructures (`0.070%` on `zipf1.2` at `b=6, s=3`).
  - **Estimator-variance finding:** Coarser sampling (`s=2 → s=5`, i.e., `1/4 → 1/32`) *increases* restructuring rate (`0.044% → 0.274%` on `zipf1.2`, `b=5`), because each single sampled hit represents $2^s$ arrivals and produces a higher-variance jump in `log_bias`.

---

## 6. Experiment 5 — Adaptive Half-Life Selector on Non-Stationary Trace (Honest Negative Result in Memory)

Source: [`engine/results/paper2_adaptive.csv`](../engine/results/paper2_adaptive.csv) (`n = 2^20`, `ops = 2n`, 4-phase trace `zipf1.2 → rapid hotspot → uniform → zipf0.99`, `hot_cap = 2%`, 5 seeds).

| Policy | Mean Latency (ns ± 95% CI) | Mean Visits (± 95% CI) | Promos% | Demots% | Avg Switches |
|---|---:|---:|---:|---:|---:|
| `fixed_n/16` | 320.9 ± 10.1 | 4.69 ± 0.39 | 1.832% | 2.822% | 0.0 |
| `fixed_n/4` | 322.7 ± 12.5 | 4.91 ± 0.25 | 1.994% | 2.230% | 0.0 |
| `fixed_n` | 324.8 ± 11.7 | 4.84 ± 0.32 | 1.834% | 2.613% | 0.0 |
| **`fixed_4n`** | **309.3 ± 4.8** | **4.58 ± 0.34** | **0.758%** | **2.006%** | 0.0 |
| `adaptive_hedge` | 325.9 ± 6.8 | 4.91 ± 0.40 | 1.628% | 3.454% | 2.0 |

**Honest Interpretation:** Unlike the disk-tiering I/O simulation (`sim_tier`, where optimizing 2% hot-tier miss ratio cuts SSD reads dramatically), `bz_enable_adaptive` does **not** improve in-memory lookup latency at `n = 2^20, ops = 2n`. Two structural reasons explain why:
1. Each `n/2` phase at `ms_rate = 1024` yields only ~512 sampled accesses (`~2` Hedge update blocks of 256), too few to react before the phase ends, while each switch adds demotion churn (`3.454%` vs. `2.006%`).
2. Miniature simulation optimizes **hot-tier miss ratio** rather than **tree search depth** (`4.58` vs. `4.91` nodes barely changes RAM lookup time).

For Paper 2, we should **not** claim in-memory latency wins for `bz_enable_adaptive`; keep it clearly scoped as a hot-tier miss-ratio selector (relevant to tiering/caching) or replace its loss signal with depth-based loss in future work.

---

## 7. Experiment 6 — Multi-Core Concurrent Scaling (`n = 2^20`, Sparse64, 3 Reps, TSan-Clean)

Source: [`engine/results/paper2_concurrent.csv`](../engine/results/paper2_concurrent.csv) (`n = 2^20 = 1,048,576`, `ops = 2,000,000`, `sparse64`, 3 independent reps, isolated state per cell, independent warmup trace, strided phases, pinned to the 6 homogeneous P-cores `cpu0–11`). Throughput in **Mops/s** (mean ± 95% $t$-CI):

| Workload | Write% | `zzf_olc_learn` 1T → 12T (scale) | `zzf_olc_oracle` 12T | `btree_olc` 12T | `art_olc` 12T | `splay_sampled` 12T | `splay_mutex` 12T | `zzf_learn` Retries% |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| `zipf0.99` | 0% | 2.77 → **27.09 ± 2.36** (9.80×) | 37.47 ± 1.85 | 63.31 ± 8.87 | 104.37 ± 38.82 | 3.82 ± 0.59 | 0.91 ± 0.01 | 6.30% |
| `zipf0.99` | 5% | 2.76 → **27.66 ± 2.02** (10.02×) | 36.28 ± 0.22 | 59.85 ± 1.52 | 114.07 ± 5.90 | 1.86 ± 0.03 | 0.90 ± 0.01 | 6.22% |
| `zipf0.99` | 10% | 2.81 → **27.82 ± 1.17** (9.89×) | 37.10 ± 1.75 | 55.63 ± 6.27 | 113.48 ± 4.90 | 1.25 ± 0.03 | 0.90 ± 0.01 | 6.23% |
| `zipf1.2` | 0% | 5.81 → **49.93 ± 2.25** (8.59×) | 76.81 ± 3.63 | 90.52 ± 4.50 | 176.05 ± 2.11 | 5.40 ± 0.11 | 1.40 ± 0.06 | 4.40% |
| `zipf1.2` | 5% | 5.98 → **49.52 ± 1.95** (8.28×) | 72.74 ± 7.48 | 80.76 ± 1.81 | 175.23 ± 1.97 | 2.26 ± 0.06 | 1.41 ± 0.02 | 4.42% |
| `zipf1.2` | 10% | 5.56 → **47.84 ± 2.61** (8.61×) | **69.97 ± 4.01** | 72.56 ± 1.83 | 165.70 ± 10.48 | 1.40 ± 0.02 | 1.38 ± 0.05 | 4.42% |
| `hotspot` | 0% | 2.07 → **21.07 ± 0.45** (10.20×) | 28.80 ± 0.47 | 53.64 ± 1.03 | 132.05 ± 3.03 | 3.35 ± 0.05 | 0.84 ± 0.01 | 7.28% |
| `hotspot` | 5% | 2.09 → **20.85 ± 0.19** (10.00×) | 28.43 ± 1.25 | 52.08 ± 2.09 | 135.35 ± 7.69 | 1.68 ± 0.04 | 0.84 ± 0.01 | 6.93% |
| `hotspot` | 10% | 2.02 → **21.11 ± 1.04** (10.44×) | 28.60 ± 1.97 | 49.75 ± 2.36 | 130.76 ± 5.58 | 1.08 ± 0.04 | 0.83 ± 0.00 | 6.70% |

### Key Takeaways (Experiment 6)
- **Near-linear scaling on 6 P-cores (12 HT threads):** `zzf_olc_learn` scales **8.28×–10.44×** across ALL workloads and write ratios (0%, 5%, 10% in-place updates) with **zero throughput drop as writes increase from 0% to 10%** (`27.09 → 27.82`, `49.93 → 47.84`, `21.07 → 21.11 Mops/s`) and only **4.4%–7.3%** optimistic retry rate (~870–1,760 total restructurings per 2M ops).
- **Win over self-adjusting BSTs under concurrency only (on one thread splay is faster, see Experiment 2):** `zzf_olc_learn` beats `splay_sampled` (CBTree-style rwlock) by **7.1×–34.2×** at 12T and beats `splay_mutex` by **25×–36×**.
- **Honest gap vs. multiway/radix DB indexes:** `btree_olc` beats `zzf_olc_learn` by **1.5×–2.5×** at 12T, and `art_olc` (now race-free) reaches **104–176 Mops/s**. Notably, `zzf_olc_oracle` (**69.97 Mops/s** on `zipf1.2 | 10% writes`) reaches within **3.6%** of `btree_olc` (**72.56 Mops/s**) despite being a binary search tree.

---

## 8. Honest Limitations & Remaining Items Before Camera-Ready Submission

To keep Paper 2 completely watertight for a Q1 algorithms / experimental algorithmics venue (TALG / Algorithmica / JEA / ALENEX / ESA):

0. **Position against splay trees honestly.** The abstract and introduction must state the single-thread result above; the claim is few restructurings and concurrent scaling, not lower latency.
1. **Concurrent structural inserts/deletes:** Experiment 6 benchmarks concurrent reads and atomic in-place value updates (with concurrent structural `rerank()`). Supporting concurrent `insert`/`delete` requires epoch-based memory reclamation (EBR) and safe arena growth (or chunked slabs instead of `realloc`).
2. **Direct C/C++ implementation of Aksenov et al.'s Splay-List (DISC '20) and CBTree (DISC '12):** Our `skiplist_morris` and `splay_sampled` are faithful architectural comparisons (explicitly named as such), not the authors' exact published codebases. For a top algorithms venue, benchmarking against the authors' actual concurrent Splay-List / CBTree code (if publicly available) would strengthen the concurrent comparison further.
3. **Theory corrections made December 2026:** Corollary 2.2 is now complete, and Theorem 4 (spurious promotions, demotion bound) was corrected; see `docs/paper2_theory.md`.
   **Morris counter epoch-decay concentration proof:** Theorem 3 in `docs/paper2_theory.md` proves exact unbiasedness and variance for stationary Morris base-$2^{1/k}$ counters, while noting epoch floor-rounding as a caveat; a formal high-probability tail bound *with* epoch decay (e.g., via martingale / supermartingale concentration on aged Morris counters) would make the theory section completely airtight for TALG/Algorithmica.
4. **CPU frequency governor:** These runs used Linux's default `powersave` governor (pinned to P-cores). Re-running on a server or with `performance` governor locked will tighten the 95% CIs on `uniform` and `hotspot`.
5. **Hardware cache-miss counters (`perf stat`):** On this machine `/proc/sys/kernel/perf_event_paranoid = 4` restricts unprivileged hardware PMU counters; running `perf stat -e L1-dcache-load-misses,LLC-load-misses,branch-misses` on a machine with PMU access will directly corroborate the `objdump` and cache-line analysis.
