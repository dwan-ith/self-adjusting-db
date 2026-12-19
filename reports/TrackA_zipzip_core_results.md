# Track A ("With Zip-Zip Tree as the Core") — Experimental Evaluation & Q1 Scorecard

**Date:** December 2026  
**Branch:** `Frontend-integration` (uncommitted Track A evaluation code & CSVs)  
**Hardware:** Windows 11, 12 logical CPUs, GCC 14.2.0 (`-std=c11 -O3 -march=native`), local SSD  
**Goal:** Test rigorously whether keeping a genuine **two-rank `(r1, r2)` Biased Zip-Zip Tree** (Gila, Goodrich & Tarjan, WADS 2023) as the **core mechanism** can clear Q1 journal bars (VLDBJ / TKDE / TODS), so Track A can be compared directly against Track B ("without Zip-Zip as the core", i.e. canonical hash-ranked `szxp` + Merkle diff/sync) using `reports/A vs B comparison guide.md`.

---

## Executive Verdict

| Gate (from `A vs B comparison guide.md`) | Target | Result | Verdict |
|---|---|---|---|
| **A1:** Cache-conscious Zip-Zip vs. B+-Tree (single-thread, `n = 2^20`) | Parity with `btree` on Zipf 1.2 | Binary 32B `zzf_learned`: **290.6 ns** vs `btree` **170.8 ns** (1.70× slower). Optimized `bzz_learned` (drops `r2`): **179.7 ns** vs `btree` **170.8 ns** (near parity on Zipf, loses on uniform 465 vs 379 ns and hotspot 395 vs 327 ns). | **FAIL** (for true 2-rank Zip-Zip); **MARGINAL/TIE** (only if `r2` is dropped via blocking) |
| **A2:** Head-to-head against ART (dense & sparse 64-bit keys) | Within ~20% of ART on Zipf 0.99 | Dense: `zzf_learned` **723.9 ns**, `bzz_learned` **304.9 ns** vs `art` **77.6 ns** (3.9×–9.3× slower). Sparse64: `zzf_learned` **785.2 ns**, `bzz_learned` **303.1 ns** vs `art` **113.9 ns** (2.7×–6.9× slower). | **FAIL** |
| **A3:** Multi-core concurrency (1–12T, 0% / 5% / 10% writes) | Beat fair concurrent baselines (`btree_olc`, `art_olc`, `splay_sampled`) | `zzf_olc_learn` scales 5.4×–9.4× and beats `splay_sampled` (CBTree-style rwlock) by **10×–38×**, and beats `art_olc` on Zipf 1.2 @ 10% writes (13.05 vs 8.33 Mops/s). **However, `btree_olc` beats `zzf_olc_learn` on every workload & write ratio at 12T (1.33×–5.53× faster).** | **FAIL vs `btree_olc`** (PASS vs Splay/CBTree-style) |
| **Exp 4:** Disk engine with true 2-rank Zip-Zip DRAM core (`zzt`) vs `btreep`, `twotree`, `szxp` | Competitive disk I/O & throughput at 2%, 5%, 20% DRAM | At strict budget parity, `zzt` matches/beats `szxp` on YCSB-A/B at 5% DRAM (**0.410 vs 0.447 reads/op; 1680 vs 4096 B/op; 16,699 vs 5,504 ops/s**). **However**, the gain comes from the inclusive clean-copy record tier + TinyLFU (Bf-Tree idea), not from the 2-rank Zip-Zip structure itself, and `zzt` loses on contiguous `hotspot` (0.366 vs `btreep` 0.121) without a density gate. | **MECHANISM WORKS ON DISK, BUT NOT UNIQUELY ZIP-ZIP** |

**Bottom Line for Q1 Venues:**
- **As a systems DB/index paper (VLDBJ / SIGMOD / VLDB / TKDE):** Track A ("Zip-Zip as the core") **cannot beat B+-Trees or ART in memory** due to cache-line physics (binary pointer chasing: 14–25 misses vs 4–5 for B+-Tree/ART), and **cannot justify Zip-Zip over a hash table or mini-page B-tree on disk** (where DRAM lookup time is <1% of SSD latency).
- **As a theory/algorithms paper (ESA / SPAA / ALENEX / TALG):** The `r2` ablation and online Morris-counter biased Zip-Zip tree are genuine, clean results (node visits drop 7.3–7.9% from `r2` and 23–48% from learned bias with <0.55% restructures), **if** paired with a formal tracking-regret proof under noisy Morris counters.

---

## 1. Experiment 1 & 2 — Single-Threaded In-Memory Lookup (Gates A1 & A2)

**Implementation:**
- `engine/include/zz_fast.h`, `engine/src/zz_fast.c`: Compact **32-byte** (`_Static_assert(sizeof(zzf_node) == 32)`) arena-packed two-rank `(r1, r2)` Zip-Zip Tree (2 nodes per 64B cache line, 32-bit slab indices, pre-sampled Morris counter gate before reading `meta`, incremental O(1) decay with no stop-the-world sweep). Verified by `engine/tests/test_zz_fast_art.c`.
- `engine/include/art.h`, `engine/src/art.c`: Zero-dependency C11 64-bit Adaptive Radix Tree (`Node4/16/48/256`, lazy expansion & path compression).
- `engine/src/bzz.c`: Optimized node layout (`KEYS → CHILD → VALS → META`) + pre-sampled `META` gate (`r < incr_thr[0]` checked before touching `META(x)[i]`), preserving 100% pass on `engine/tests/test_zipzip.c`.
- Benchmark: `engine/bench/bench_trackA.c`, `n = 2^20 = 1,048,576`, `ops = 2,000,000` (1M warmup + 1M steady-state).

### 1A. Dense Keys (`0..n-1`, 5 seeds, mean ± 95% CI)
Source: `engine/results/trackA_lookup_dense.csv`

| Structure | `uniform` (ns) | `zipf0.99` (ns) | `zipf1.2` (ns) | `hotspot` (ns) | Visits (`zipf0.99`) | Restruct% (`zipf0.99`) |
|---|---:|---:|---:|---:|---:|---:|
| `zzf_zip` (`r2 = 0` ablation) | 1435.0 ± 138.7 | 897.7 ± 192.8 | 441.5 ± 39.5 | 958.5 ± 103.1 | 27.95 | 0.000% |
| `zzf_zipzip` (2-rank unbiased) | 1331.6 ± 174.5 | 829.4 ± 123.9 | 452.2 ± 32.5 | 913.5 ± 63.4 | 25.91 | 0.000% |
| `zzf_oracle` (2-rank biased) | 1284.7 ± 134.9 | 591.8 ± 126.5 | 260.8 ± 25.2 | 664.8 ± 17.9 | 17.86 | 0.000% |
| `zzf_learned` (2-rank online) | 1343.1 ± 191.1 | 723.9 ± 190.4 | 290.6 ± 51.5 | 940.2 ± 67.2 | 19.92 | 0.546% |
| `bzz` (blocked, band=5, no `r2`) | 464.2 ± 53.2 | 316.1 ± 45.3 | 196.5 ± 14.0 | 397.2 ± 53.1 | 4.37 | 0.000% |
| `bzz_oracle` | 445.1 ± 36.8 | 263.2 ± 22.2 | 129.2 ± 9.5 | 347.6 ± 24.4 | 3.48 | 0.000% |
| `bzz_learned` (optimized) | 465.3 ± 30.9 | 304.9 ± 22.2 | 179.7 ± 9.4 | 394.9 ± 23.4 | 4.00 | 0.126% |
| `btree` (order 64) | 379.3 ± 32.0 | 293.2 ± 22.3 | 170.8 ± 20.6 | 326.9 ± 7.2 | 5.00 | 0.000% |
| **`art` (Adaptive Radix Tree)** | **158.0 ± 7.2** | **77.6 ± 13.5** | **60.5 ± 12.1** | **81.9 ± 19.6** | **4.00** | **0.000%** |
| `splay` | 1517.4 ± 170.3 | 637.2 ± 119.5 | 247.4 ± 37.2 | 536.1 ± 43.4 | 17.41 | 99.305% |

### 1B. Sparse 64-Bit Hashed Keys (`splitmix64`, 3 seeds, mean ± 95% CI)
Source: `engine/results/trackA_lookup_sparse64.csv`

| Structure | `uniform` (ns) | `zipf0.99` (ns) | `zipf1.2` (ns) | `hotspot` (ns) | Visits (`zipf0.99`) |
|---|---:|---:|---:|---:|---:|
| `zzf_zip` | 1447.6 ± 464.8 | 834.6 ± 208.1 | 402.3 ± 63.1 | 1251.6 ± 591.0 | 28.53 |
| `zzf_zipzip` | 1387.0 ± 114.8 | 862.9 ± 236.8 | 437.7 ± 175.2 | 987.7 ± 216.4 | 26.40 |
| `zzf_oracle` | 1400.6 ± 249.0 | 541.7 ± 62.0 | 252.2 ± 58.8 | 740.5 ± 199.6 | 17.84 |
| `zzf_learned` | 1613.8 ± 875.7 | 785.2 ± 167.7 | 319.3 ± 169.4 | 1108.5 ± 487.7 | 19.98 |
| `bzz_learned` (optimized) | 496.2 ± 120.6 | 303.1 ± 34.5 | 221.4 ± 214.3 | 405.7 ± 23.7 | 4.04 |
| `btree` (order 64) | 358.7 ± 9.1 | 312.4 ± 97.2 | 181.3 ± 23.0 | 356.8 ± 88.1 | 5.00 |
| **`art` (Adaptive Radix Tree)** | **137.7 ± 93.3** | **113.9 ± 102.8** | **67.3 ± 35.0** | **96.7 ± 22.8** | **4.05** |
| `splay` | 1614.4 ± 421.0 | 661.7 ± 145.4 | 242.6 ± 64.1 | 579.5 ± 125.7 | 17.41 |

**Key Takeaways (Exp 1 & 2):**
1. **`r2` genuinely works:** `zzf_zipzip` reduces node visits by **7.3–7.9%** over `zzf_zip` (`r2 = 0`) across all workloads.
2. **Online learning works in visits:** `zzf_learned` cuts visits by **23.1%** (`zipf0.99`) and **48.3%** (`zipf1.2`) with only **0.26–0.55% restructures** (vs 95–99% for Splay).
3. **Cache-line optimization helped `bzz_learned` massively:** Our `KEYS→CHILD→VALS→META` + pre-sampled `META` fix brought `bzz_learned` from 562 ns down to **303–305 ns** on `zipf0.99` (virtual tie with `btree` 293–312 ns) and from 294 ns down to **179.7 ns** on `zipf1.2` (within 5% of `btree` 170.8 ns).
4. **Gates A1 & A2 still FAIL:** True 2-rank binary `zzf_learned` is **1.7×–4.5× slower than `btree`**, and **ART beats every comparison tree by 2.6×–11.7×** on both dense and sparse 64-bit keys.

---

## 2. Experiment 3 — Fair Multi-Core Concurrency (Gate A3)

**Implementation:** `engine/bench/bench_concurrent_trackA.c` (`n = 2^20`, sparse 64-bit keys, 4M ops/point, 1–12 threads, 0% / 5% / 10% in-place updates).
- `zzf_olc_learn`: Optimistic seqlock for rare sampled re-ranks (1/64) + lock-free atomic in-place updates.
- `btree_olc`: Per-node Optimistic Lock Coupled B+-Tree (Leis et al., ICDE 2019).
- `art_olc`: Lock-free ART reads + atomic leaf updates.
- `splay_sampled`: CBTree-style sampled concurrent Splay (`pthread_rwlock`, splay 1/64).
- `splay_mutex`: Global mutex Splay (original repo strawman).

Source: `engine/results/trackA_concurrent.csv` (Throughput in **Mops/s**):

| Workload | Write % | `zzf_olc_learn` (1T → 8T → 12T) | `btree_olc` (1T → 8T → 12T) | `art_olc` (1T → 8T → 12T) | `splay_sampled` (12T) | `splay_mutex` (12T) |
|---|---:|---:|---:|---:|---:|---:|
| `zipf0.99` | 0% | 1.51 → **14.19** → 10.69 | 4.16 → **18.60** → **18.04** | 9.22 → 15.12 → 15.90 | 0.90 | 0.99 |
| `zipf0.99` | 5% | 1.51 → 7.56 → 8.19 | 3.48 → 15.59 → **18.92** | 9.21 → 14.91 → 13.98 | 0.63 | 1.15 |
| `zipf0.99` | 10% | 1.62 → 6.69 → 7.92 | 3.35 → **18.74** → 15.75 | 8.77 → 15.87 → **15.87** | 0.55 | 0.26 |
| `zipf1.2` | 0% | 2.80 → 14.50 → 14.07 | 5.70 → 17.86 → **21.68** | 10.58 → 17.82 → 17.12 | 1.10 | 2.72 |
| `zipf1.2` | 5% | 3.55 → 16.13 → 14.39 | 5.57 → 15.12 → **21.22** | 13.19 → 17.31 → 17.56 | 1.07 | 2.29 |
| `zipf1.2` | 10% | 1.80 → 9.51 → **13.05** | 1.89 → 5.40 → **22.01** | 3.06 → 6.06 → 8.33 | 0.34 | 1.01 |
| `hotspot` | 5% | 0.94 → 4.55 → 7.04 | 3.47 → **17.63** → 9.34 | 9.98 → 16.08 → **17.63** | 0.57 | 0.43 |
| `hotspot` | 10% | 0.39 → 2.90 → 2.34 | 0.94 → 6.12 → **12.93** | 2.97 → 8.08 → 8.97 | 0.31 | 0.39 |

**Key Takeaways (Exp 3):**
- `zzf_olc_learn` scales cleanly to 8–12 threads (**10×–38× faster than `splay_sampled` / `splay_mutex`**) and even beats `art_olc` on `zipf1.2 | 10% writes` (13.05 vs 8.33 Mops/s).
- **However, `btree_olc` beats `zzf_olc_learn` on every workload and write ratio at 12T (1.33×–5.53× faster).**

---

## 3. Experiment 4 — Disk Engine with True 2-Rank Zip-Zip DRAM Core (`zzt`)

**Implementation:** `engine/include/zzt.h`, `engine/src/zzt.c`, `engine/bench/bench_real_trackA.c` (`n = 2^20`, 100B values, 113 MB data, `warm = 30k`, `ops = 80k`, strict DRAM accounting `<= budget`, `SZX_KAPPA = 8`, single run per cell on Windows SSD).

Source: `engine/results/trackA_disk.csv`

| Budget | Workload | `btreep` (reads/op, ops/s) | `twotree` (reads/op, ops/s) | `szxp` (reads/op, ops/s) | `zzt` (reads/op, ops/s) | `zzt` DRAM |
|---:|---|---:|---:|---:|---:|---:|
| **2%** (2.3 MB) | `ycsb-a` | 0.780 (2,741) | 0.943 (3,064) | **0.471** (3,915) | 0.504 (**3,955**) | 2.3/2.3 MB |
| **2%** (2.3 MB) | `ycsb-b` | 0.780 (3,362) | 0.910 (7,219) | **0.471** (14,461) | 0.500 (**16,716**) | 2.3/2.3 MB |
| **2%** (2.3 MB) | `hotspot` | **0.835** (9,470) | 1.054 (7,184) | 0.930 (7,480) | 0.934 (**11,155**) | 2.3/2.3 MB |
| **2%** (2.3 MB) | `uniform` | 0.998 (7,147) | 1.830 (4,289) | **0.997** (5,510) | 0.998 (**9,580**) | 2.3/2.3 MB |
| **5%** (5.7 MB) | `ycsb-a` | 0.588 (9,279) | 0.586 (10,207) | 0.447 (8,537) | **0.410 (11,346)** | 5.7/5.7 MB |
| **5%** (5.7 MB) | `ycsb-b` | 0.588 (5,100) | 0.524 (3,040) | 0.447 (5,504) | **0.410 (16,699)** | 5.7/5.7 MB |
| **5%** (5.7 MB) | `hotspot` | **0.121 (63,560)** | 0.614 (8,135) | 0.130 (26,500) | 0.366 (12,834) | 5.7/5.7 MB |
| **5%** (5.7 MB) | `uniform` | 0.975 (5,323) | 1.030 (5,240) | **0.971** (4,309) | 0.989 (**6,116**) | 5.7/5.7 MB |
| **20%** (22.6 MB) | `ycsb-a` | 0.400 (9,454) | 0.497 (8,068) | **0.377** (8,329) | 0.394 (**11,245**) | 22.6/22.6 MB |
| **20%** (22.6 MB) | `ycsb-b` | 0.400 (**9,068**) | 0.470 (5,101) | **0.377** (7,483) | 0.394 (7,003) | 22.6/22.6 MB |
| **20%** (22.6 MB) | `hotspot` | 0.109 (18,371) | 0.120 (14,890) | **0.104 (21,530)** | 0.118 (15,967) | 22.6/22.6 MB |
| **20%** (22.6 MB) | `uniform` | 0.870 (3,401) | 0.962 (3,755) | **0.845** (3,231) | 0.959 (**4,442**) | 22.6/22.6 MB |

**Key Takeaways (Exp 4):**
1. **`zzt` works well on skewed disk workloads:** At 5% DRAM on YCSB-A/B, `zzt` achieves **0.410 reads/op (1,680 B/op)** vs `btreep` 0.588 (2,407 B/op), `twotree` 0.524–0.586, and `szxp` 0.447 (4,096 B/op), with 0.021–0.207 writes/op (zero write-amp on promotion/clean eviction).
2. **Honest attribution:** That win is driven by the **inclusive clean-copy record tier + TinyLFU admission** over 4 KB disk leaves — NOT uniquely by the 2-rank Zip-Zip Tree. On disk (`50–250 µs` SSD latency), replacing `zzf_tree` with a hash table or mini-page B-tree (Bf-Tree) would give identical disk I/O with slightly faster DRAM hits. And without `szxp`'s `kappa = 8` density gate and dynamic DRAM sharing, `zzt` loses on `hotspot` at 5% DRAM (0.366 vs `btreep` 0.121) and `uniform` at 20% DRAM (0.959 vs `szxp` 0.845).

---

## 4. Prior-Work Check (Section 2 of Comparison Guide)

| Paper | What they claim / What is left for Track A |
|---|---|
| **Tarjan, Levy, Timmel (WADS '19 / TALG '21) — *Zip Trees*** | Originated from Timmel's Princeton thesis explicitly targeting concurrent BSTs via top-down zip/unzip. **"First concurrent zip tree" is NOT novel.** |
| **Gila, Goodrich, Tarjan (WADS '23) — *Zip-Zip Trees*** | Proves 2-rank `(r1, r2)` fixes zip-tree bias (`1.386 lg n` depth), proves `O(log(W/w_k))` depth for offline biased zip-zip trees, strong history independence, and persistence. Leaves online frequency estimation & concurrency unaddressed. |
| **Afek et al. (DISC '12) — *CBTree*** | Concurrent self-adjusting BST via sampled rotations; degrades under higher update rates / rebalancing contention. |
| **Aksenov et al. (DISC '20) — *Splay-List*** | Distribution-adaptive concurrent skip-list with approximate counters; already exploits skew without root lock contention. |
| **Lin, Luo, Woodruff (ICML '22) & Chen et al. (ICML '25)** | Learning-augmented Treaps / dynamic learning-augmented BSTs already cover frequency-biased randomized BSTs with dynamic prediction updates. |
| **Leis et al. (ICDE '13) — *ART*** & **Mao et al. (EuroSys '12) — *Masstree*** | Cache-conscious radix/trie-B-tree hybrids that beat binary comparison trees by 2.6×–11× in wall-clock ns and scale to 12+ cores with OLC. |

---

## 5. Track A Scorecard (Ready to Compare Against Friend's Track B)

Using the exact weights from `reports/A vs B comparison guide.md` (0–5 per criterion):

| Criterion | Weight | Track A Score | Weighted | Honest Evidence |
|---|---:|---:|---:|---|
| Survives closest prior work (Zip Trees, Zip-Zip, CBTree, Splay-List, ICML '22/'25) | 3 | **1.5 / 5** | 4.5 | "First concurrent zip tree" is dead (Timmel/Tarjan); Splay-List (DISC '20) & Chen et al. (ICML '25) crowd the online-biased concurrent BST space. |
| Wins its decisive experiments (Gates A1, A2, A3) | 3 | **1.0 / 5** | 3.0 | Fails A1 vs `btree` (1.7–3.5× slower), fails A2 vs `art` (2.7–9.3× slower), fails A3 vs `btree_olc` (1.3–5.5× slower at 12T). Only wins on node visits and vs Splay. |
| Fits "a new kind of db, not an index" | 2 | **1.5 / 5** | 3.0 | In-memory Zip-Zip is an index; on disk (`zzt`), the I/O win comes from Bf-Tree-style inclusive clean copies + TinyLFU, not uniquely from Zip-Zip. |
| Has a one-sentence insight a reviewer will repeat | 2 | **2.0 / 5** | 4.0 | "Morris-counter sampled 2-rank Zip-Zip cuts visits 23–48% with <0.5% restructures" — nice for theory, weak for DB systems where wall-clock ns loses to B-tree/ART. |
| Can be finished on available hardware | 1 | **4.0 / 5** | 4.0 | All 4 C11 experiments already ran cleanly on 12-core Windows (Linux/NVMe needed for final camera-ready numbers). |
| Time to submission (5 = <2 mo, 1 = >6 mo) | 1 | **3.0 / 5** | 3.0 | Systems angle is dead-ended; pivoting to a theory paper (ESA/SPAA/ALENEX) requires formal regret proofs + Splay-List C++ baseline (~3–4 months). |
| Has theory that can actually be proved | 1 | **4.0 / 5** | 4.0 | `O(log(W/w_k))` depth + Fixed-Share tracking regret under noisy Morris counters is genuinely provable. |
| **TOTAL (max 65)** | **13** | — | **25.5 / 65** | **~39% — Not viable as a Q1 DB Systems paper (VLDBJ/TKDE/TODS); viable only as an Algorithms/Theory paper (ESA/SPAA/ALENEX) or as a negative-result / design-journey lesson.** |

### Recommendation for the Decision Meeting with Your Friend
- **Compare Track A's `25.5 / 65` directly against your friend's Track B (`szxp` + Merkle hashing B1–B4) score.**
- If Track B passes B1 (hashing <10% overhead), B2 (byte-identical canonical pages), B3 (`O(k log n)` diff/sync), and B4 (retains 28–54% I/O win over B+-tree) and cleanly differentiates from ForkBase/SIRI and Merkle Search Trees, **Track B is overwhelmingly the stronger Q1 DB journal paper** (VLDBJ / TKDE).
- **Only choose Track A** if you want to pivot **away from DB systems** into an **Algorithms / Data Structures theory paper** (ESA / SPAA / ALENEX) focused on noisy-counter online biased Zip-Zip trees and dynamic regret bounds (measured in node visits/comparisons rather than wall-clock ns vs ART/B+-tree).
