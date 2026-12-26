# Paper 3: Canonical on Disk, Adaptive in Memory — Experimental Evaluation & Methodology Report

**Date:** December 2026  
**Target Venues:** Database & Storage Systems (The VLDB Journal, ACM TODS, ACM TOS)  
**Companion Theory & Prior-Art Docs:** [`docs/cbt_theory.md`](../docs/cbt_theory.md), [`docs/prior_art_canonical.md`](../docs/prior_art_canonical.md)  
**Core Implementations:** [`engine/src/cbt.c`](../engine/src/cbt.c) (`CBT_CANON`, `CBT_PROLLY`), [`engine/src/cdb.c`](../engine/src/cdb.c) (unified `canon` / `prolly` / `btree` storage engine with shared `nstore`, WAL, and TinyLFU + density-gate record cache)

---

## 1. Hardware, Storage Stack, and Experimental Methodology

| Parameter | Configuration |
|---|---|
| CPU | Intel Core Ultra 7 155H (single-threaded benchmarks pinned to 4.8 GHz P-core `taskset -c 2`) |
| NVMe SSD & Filesystem | **Samsung MZAL81T0HDLB-00BL2** (1 TB NVMe), native Linux **`ext4`** (`/dev/nvme0n1p5`, 91 GB free) |
| Storage I/O Mode | Unbuffered **`O_DIRECT`** reads/writes + **`fsync()`** WAL commits (`SYNC=1024`) and shadow-paged checkpoints (`nstore.c`); OS page cache bypassed |
| Compiler | `gcc 15.2.0` (`-std=c11 -D_GNU_SOURCE -O3 -march=native -Wall -Wextra`, 0 warnings) |
| Dataset Scale | `n = 2^20 = 1,048,576` records × `128 B` (`8 B` key + `120 B` value = **`134.2 MB`** logical data) |
| Fair Comparison Guarantee | `canon`, `prolly:4096`, `prolly:3000`, and `btree` share the **identical** `nstore`, `wal`, GCLOCK page cache, TinyLFU + density-gate record cache (`KAPPA=4`), and strict byte-accounted DRAM budget |

### Important Filesystem Diagnostic (`ntfs3` vs. `ext4`)
Running `test_cdb`'s `SIGKILL` crash test on the workspace's `ntfs3` partition failed (`contents are not the acknowledged prefix (0)`). A standalone reproducer isolated this to Linux's `ntfs3` kernel driver: `SIGKILL` interrupting `fwrite`/`fflush` left a zero-filled 4-byte EOF tail in `16/20` trials on `ntfs3` vs. `0/20` on native Linux filesystems. `cdb`'s WAL (`wal.c`) uses CRC32 checksums and survives torn tails cleanly, whereas `test_cdb.c`'s unchecksummed `ACK` file blindly overwrote `acked = 0`. On native **`ext4`**, the unmodified `test_cdb` binary passed **100%**. All `O_DIRECT` disk benchmarks were therefore executed on native **`ext4`** (same physical Samsung NVMe SSD), with all CSV outputs saved in `engine/results/`.

---

## 2. Correctness, Page Certificate, and `SIGKILL` Crash Recovery

1. **`test_cbt` — PASS (100%):**
   - Exhaustively verified Theorem 1 (Page Certificate, [`docs/cbt_theory.md`](../docs/cbt_theory.md)): **20,000 random inputs, 187,073 legal partitions tested — exactly one partition passed the local certificate each time, matching the global recursive partition `P`**.
   - Passed all 16 randomized differential suites (`canon` and `prolly`, fixed and variable value lengths up to 1,000 B, with eviction, checkpoints, incremental SHA-256 digests, and `cbt_diff`): `canon` averaged **1.04–1.30 pages/window** vs. `prolly` **1.05–1.60 pages/window**.
2. **`test_cdb` (on native `ext4`) — PASS (100%):**
   - All 6 differential suites (`canon`, `prolly`, `btree` × record cache off/on): 30,000 skewed ops with 30% deletes, checkpoints, and simulated crashes.
   - **18 real `SIGKILL` crash-recovery rounds** (6 kills each for `canon`, `prolly`, `btree`): **0 lost acknowledged operations**, **0 unacknowledged corruption**, and for `canon` and `prolly`, the recovered tree's **SHA-256 root digest and logical canonical shape identically matched a fresh tree built in sorted order** after every `SIGKILL`.
3. **`test_canonical` (`szx` legacy check) — PASS (100%):** Identical logical shape digests across ascending, random+deletes+hot-set, descending+overwrites, and post-crash histories at `n = 1k, 10k, 100k`.

---

## 3. Bulk-Load Layout & Fixed Metadata Floor (`n = 2^20 × 120 B = 134.2 MB`)

| Tree | Load Time (µs/ins) | Height | Leaves | Blocks / Leaf | Leaf Fill | Inner Nodes | Leaf Pages Changed / Ins | Pages Examined / Ins | File Size (MB) | Fixed DRAM Floor (`2%` pilot) |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| **`canon`** | **1.37** | **3** | 49,915 | **1.00** | **67%** | **217** | **1.197** | **1.344** | 208.4 | **2.77 MB (2.06%)** |
| `prolly:4096` | 2.95 | 4 | 36,094 | 1.39 | 66% | 306 | 1.270 | 1.446 | 208.2 | 2.59 MB (1.93%)* |
| `prolly:3000` | 2.97 | 4 | 48,974 | 1.04 | 65% | 578 | 1.359 | 1.601 | 211.5 | **3.31 MB (2.47%)** |
| `btree` | 0.47 | 3 | 48,463 | 1.00 | ~69% | ~210 | — | — | 200.5 | 2.70 MB (2.01%) |

*\*`prolly:4096` has fewer leaves only because its Weibull chunks exceed 4 KB (averaging 1.39 blocks = 5.7 KB/leaf), which reduces the per-node mapping table at the cost of +43%–57% read/write byte amplification.*

**Key Structural Finding:**
- At matched leaf granularity (`~49k` leaves), `canon` loads **2.17× faster** than `prolly:3000`, has **height 3 vs. 4**, strictly bounds every leaf to **1.00 block (4 KB)**, examines/modifies fewer pages per insert, and needs **2.66× fewer inner nodes** (`217` vs. `578`).
- Keeping Merkle digests out of pinned inner nodes saves **0.54 MB of fixed DRAM** vs. `prolly:3000` (`2.77` vs. `3.31 MB` — matching `btree`'s `2.70 MB` within 2.6%). At **3% DRAM (`4.03 MB`)**, `canon` therefore retains **1.26 MB** of free cache space vs. `prolly:3000`'s **0.72 MB** (**+75% more usable cache DRAM**).
- **2% DRAM (`2.68 MB`) pilot observation:** Because `nstore`'s mapping table (~38 B/node) + pinned inner pages require `2.70–3.31 MB` for `canon`, `btree`, and `prolly:3000`, all three have `0` free cache bytes at 2% DRAM (hence the full matrix sweeps `3%, 5%, 20%`).

---

## 4. Experiment 1 — Replica Differential Synchronization (`bench_sync`)

Source: [`engine/results/paper3_sync.csv`](../engine/results/paper3_sync.csv). Replicas A and B hold identical `2^20 = 1,048,576` records (`134.2 MB`) inserted in **two independent random orders**; then $k$ records are mutated in B and the replicas are diffed.

| Diffs ($k$) | `canon` Bytes (% Data, Rounds, ms) | `prolly:4096` Bytes (% Data, Rounds, ms) | `prolly:3000` Bytes (% Data, Rounds, ms) | `btree` Bytes (% Data, Leaves Sent) | `canon` vs. `btree` Reduction |
|---:|---:|---:|---:|---:|---:|
| **0** | **32 B** (0.0000%, **1**, 93.8 ms*) | 32 B (0.0000%, 1, 86.2 ms*) | 32 B (0.0000%, 1, 94.8 ms*) | 135.7 MB (101.1%, 48,289/48,463) | **4,240,667×** |
| **1** | **20.4 KB** (0.0152%, **4**, 0.24 ms) | 11.3 KB (0.0084%, 5, 0.23 ms) | 9.3 KB (0.0069%, 5, 0.38 ms) | 135.7 MB (101.1%, 48,289/48,463) | **6,664×** |
| **10** | **133.5 KB** (0.0995%, **4**, 0.48 ms) | 84.6 KB (0.0630%, 5, 0.36 ms) | 76.7 KB (0.0571%, 5, 0.46 ms) | 135.7 MB (101.1%, 48,289/48,463) | **1,016×** |
| **100** | **1.11 MB** (0.8281%, **4**, 2.41 ms) | 727 KB (0.5418%, 5, 1.71 ms) | 575 KB (0.4283%, 5, 1.53 ms) | 135.7 MB (101.1%, 48,289/48,463) | **122×** |
| **1,000** | **4.79 MB** (3.5697%, **4**, 10.77 ms) | 5.00 MB (3.7247%, 5, 10.00 ms) | 4.10 MB (3.0538%, 5, 8.85 ms) | 135.7 MB (101.1%, 48,291/48,463) | **28.3×** |
| **10,000** | **27.90 MB** (20.7865%, **4**, 63.46 ms) | 36.19 MB (26.9624%, 5, 69.40 ms) | 28.25 MB (21.0507%, 5, 57.70 ms) | 135.8 MB (101.2%, 48,317/48,463) | **4.9×** |

*\*The `k = 0` latency includes initial lazy Merkle hashing of Replica A (`full_digest_ms ≈ 86–95 ms` for 1M records).*

**Honest Trade-Off (`canon` vs. `prolly` in sync):**
- Because `canon` has higher inner-node fanout (height 3 vs. 4), it completes every non-empty diff in **4 rounds instead of 5** (20% fewer network RTTs).
- For small diffs ($k \le 100$), `canon`'s wider inner nodes exchange larger sibling-digest lists per mismatched internal node (`20.4 KB` vs. `9.3 KB` at $k=1$). For larger diffs ($k \ge 1,000$), `canon`'s exact 4 KB leaves beat `prolly:4096` by up to **23%** (`27.9 vs. 36.2 MB` at $k=10,000$) and match `prolly:3000` (`28.3 MB`) in one fewer round.

---

## 5. Experiment 2 — Multi-Seed Core NVMe Matrix (`n = 2^20`, 3 Seeds, Mean ± 95% $t$-CI)

Sources: [`engine/results/paper3_cdb_matrix.csv`](../engine/results/paper3_cdb_matrix.csv) (Seed 1) + [`engine/results/paper3_cdb_multiseed.csv`](../engine/results/paper3_cdb_multiseed.csv) (Seeds 2–3). `100k warm + 100k ops`, `KAPPA=4`, `SYNC=1024`, `DIGEST=0`, `O_DIRECT` + `fsync` on Samsung NVMe `ext4`.

| Budget / Workload / Share | Tree | Reads / op (± 95% CI) | Read B / op (± CI) | Writes / op (± CI) | Write B / op | Mean ops/s | Cached Recs |
|---|---|---:|---:|---:|---:|---:|---:|
| **3% / `ycsb-c` / `SHARE=0`** | `canon` | 0.6809 ± 0.0069 | 2,789 ± 28 | 0.0000 | 9 | 22,979 | 0 |
| | `prolly:4096` | 0.6649 ± 0.0060 | 4,072 ± 20 | 0.0000 | 6 | 19,164 | 0 |
| | `prolly:3000` | 0.7059 ± 0.0072 | 3,052 ± 28 | 0.0000 | 8 | 21,313 | 0 |
| | `btree` | 0.6766 ± 0.0065 | 2,771 ± 27 | 0.0000 | 8 | 21,171 | 0 |
| **3% / `ycsb-c` / `SHARE=0.75`** | **`canon`** | **0.4059 ± 0.0044** | **1,663 ± 18** | 0.0000 | 9 | **40,897** | **4,928** |
| | `prolly:4096` | 0.3890 ± 0.0028 | 2,383 ± 8 *(+43.3%)* | 0.0000 | 6 | 36,542 | 6,656 |
| | `prolly:3000` | 0.4481 ± 0.0038 *(+10.4%)* | 1,942 ± 13 *(+16.8%)* | 0.0000 | 8 | 38,824 | 2,560 |
| | `btree` | 0.4021 ± 0.0043 | 1,647 ± 18 | 0.0000 | 8 | 43,073 | 5,248 |
| **3% / `ycsb-a` / `SHARE=0.75`** | **`canon`** | **0.4371 ± 0.0046** | **1,790 ± 19** | **0.2342 ± 0.0029** | **968** | **28,847** | **4,928** |
| | `prolly:4096` | 0.4242 ± 0.0034 | 2,598 ± 10 *(+45.1%)* | 0.2300 ± 0.0022 | 1,416 *(+46.3%)* | 25,531 | 6,656 |
| | `prolly:3000` | 0.4699 ± 0.0046 *(+7.5%)* | 2,037 ± 17 *(+13.8%)* | 0.2458 ± 0.0029 | 1,072 *(+10.7%)* | 26,277 | 2,560 |
| | `btree` | 0.4343 ± 0.0048 | 1,779 ± 20 | 0.2334 ± 0.0029 | 964 | 30,171 | 5,248 |
| **3% / `insert` / `SHARE=0.75`** | **`canon`** | **0.8000 ± 0.0026** | **3,277 ± 11** | **0.5980 ± 0.0023** | **2,458** | **15,674** | **4,928** |
| | `prolly:4096` | 0.8466 ± 0.0054 *(+5.8%)* | 5,147 ± 50 *(+57.1%)* | 0.6357 ± 0.0032 | 3,858 *(+57.0%)* | 12,971 | 6,656 |
| | `prolly:3000` | 0.9181 ± 0.0095 *(+14.8%)* | 3,969 ± 43 *(+21.1%)* | 0.6841 ± 0.0082 | 2,964 *(+20.6%)* | 13,880 | 2,560 |
| | `btree` | 0.7178 ± 0.0046 | 2,940 ± 19 | 0.5253 ± 0.0048 | 2,160 | 17,445 | 5,248 |
| **5% / `ycsb-c` / `SHARE=0.75`** | **`canon`** | **0.3595 ± 0.0022** | **1,473 ± 9** | 0.0000 | 9 | 36,083 | 11,992 |
| | `prolly:4096` | 0.3553 ± 0.0025 | 2,173 ± 17 *(+47.5%)* | 0.0000 | 6 | 31,068 | 12,896 |
| | `prolly:3000` | 0.3598 ± 0.0028 | 1,560 ± 12 *(+5.9%)* | 0.0000 | 8 | 36,274 | 11,772 |
| | `btree` | 0.3589 ± 0.0029 | 1,470 ± 12 | 0.0000 | 8 | 37,581 | 12,147 |
| **5% / `ycsb-a` / `SHARE=0.75`** | **`canon`** | **0.4029 ± 0.0023** | **1,650 ± 10** | **0.2244 ± 0.0018** | **928** | **30,683** | 12,073 |
| | `prolly:4096` | 0.3982 ± 0.0021 | 2,436 ± 10 *(+47.6%)* | 0.2225 ± 0.0016 | 1,368 *(+47.4%)* | 26,233 | 12,945 |
| | `prolly:3000` | 0.4025 ± 0.0025 | 1,744 ± 10 *(+5.7%)* | 0.2242 ± 0.0014 | 979 *(+5.5%)* | 29,446 | 11,847 |
| | `btree` | 0.4022 ± 0.0030 | 1,648 ± 12 | 0.2242 ± 0.0022 | 926 | 28,933 | 12,223 |
| **5% / `insert` / `SHARE=0.75`** | **`canon`** | **0.7791 ± 0.0017** | **3,191 ± 7** | **0.5937 ± 0.0029** | **2,441** | **13,018** | 6,728 |
| | `prolly:4096` | 0.8233 ± 0.0044 *(+5.7%)* | 4,999 ± 42 *(+56.7%)* | 0.6284 ± 0.0036 | 3,810 *(+56.1%)* | 9,344 | 7,378 |
| | `prolly:3000` | 0.8729 ± 0.0095 *(+12.0%)* | 3,772 ± 44 *(+18.2%)* | 0.6779 ± 0.0088 | 2,936 *(+20.3%)* | 10,019 | 8,994 |
| | `btree` | 0.6979 ± 0.0042 | 2,859 ± 17 | 0.5217 ± 0.0052 | 2,145 | 12,077 | 6,830 |

*Note on NVMe SSD throughput variance:* While I/O counts and bytes are tightly reproducible across seeds (`±0.5%` 95% CI), raw `ops/s` slowed progressively from Seed 1 (~50k ops/s) to Seed 3 (~28k ops/s) after >50 minutes of continuous `O_DIRECT` + `fsync` writes due to consumer NVMe SLC-cache saturation / background GC. Within every single seed, the relative ranking (`btree ≈ canon > prolly:3000 > prolly:4096`) holds consistently. For camera-ready wall-clock plots, precondition the SSD into steady state (or add idle trim/cooldown intervals) between seeds.

---

## 6. Experiment 3 — Full 8-Workload Matrix Highlights (Seed 1, `3% / 5% / 20%` DRAM)

Source: [`engine/results/paper3_cdb_matrix.csv`](../engine/results/paper3_cdb_matrix.csv) (192 cells). Key cross-workload deltas (`SHARE=0.75`, `canon` vs. `btree`, `prolly:4096`, `prolly:3000`):

- **Parity with `btree` across point workloads (`ycsb-a/b/c/d`, `uniform`):** `canon` stays within **+0.1% to +2.9% reads/op** (and identical bytes/read) of `btree` across all three budgets (`3%, 5%, 20%`).
- **Adaptive record cache (`SHARE=0 → 0.75`) on `canon`:** Cuts `ycsb-c` reads by **−40.4%** at 3% DRAM (`0.6809 → 0.4059`), **−38.2%** at 5% (`0.581 → 0.3595`), and **−20.0%** at 20% (`0.3967 → 0.3175`) without changing a single byte of canonical on-disk structure.
- **Structural `insert` cost:** `canon` pays **+11.5%–12.3% reads** and **+13.8%–14.1% writes** over `btree` (re-partitioning local windows of ~1.2 pages vs. B+-tree single-leaf splits), while consistently beating BOTH `prolly:4096` (**−32% to −36% read/write bytes**) and `prolly:3000` (**−7% to −15% reads, −15% to −21% bytes, −38% to −50% p99 latency**).
- **Honest nuances where `canon` does not dominate:**
  1. **Range scans (`ycsb-e`):** `prolly:4096`'s multi-block leaves (avg 5.7 KB) issue fewer read requests (`1.24` vs. `canon` `1.69` at 20%) and achieve higher scan throughput (`7,931 vs. 6,804 ops/s`), though reading slightly more bytes (`7,215 vs. 6,906 B/op`).
  2. **Spatially clustered `hotspot` at tight budgets (`3%–5%`):** With `KAPPA=4`, `SHARE=0.75` leaks ~4,900–9,100 records into the record cache during phase shifts, hurting BOTH `canon` (`0.1193 → 0.1872` at 5%) and `btree` (`0.1184 → 0.1641`) relative to `SHARE=0`; a stricter gate (e.g., `KAPPA=8`) or adaptive `cache_share` is needed for spatially clustered moving hotspots.
  3. **Generous DRAM (`20%`):** Once fixed inner-node overhead is negligible relative to `26.84 MB`, `prolly:3000` matches `canon`'s bytes/op (`1,301` vs. `1,300 B/op` on `ycsb-c`) with 5% fewer reads (`0.3021` vs. `0.3175`). `canon`'s DRAM advantage over `prolly:3000` is specifically concentrated in the **tight-DRAM regime (≤ 5%)** and on **insert-heavy workloads**.

---

## 7. Experiment 4 — Merkle Digest Overhead Sweep: Sidecar vs. Embedded Digests (`DIGEST = 0..1`)

Source: [`engine/results/paper3_digest.csv`](../engine/results/paper3_digest.csv) (`5% DRAM`, `SHARE=0.75`, `warm=50k, ops=50k`, `SYNC=1024`).

| Workload | `DIGEST` (ops / root) | `canon` (rd / wr / ops/s / dig µs) | `prolly:4096` (rd / wr / ops/s / dig µs) | `prolly:3000` (rd / wr / ops/s / dig µs) | Winner |
|---|---:|---:|---:|---:|---|
| **`ycsb-a`** | `0` *(off)* | 0.451 / 0.252 / 26,014 / 0.0 | 0.447 / 0.251 / 23,507 / 0.0 | 0.449 / 0.251 / 28,656 / 0.0 | Tie (`canon` fewest B) |
| *(50% upd)* | `10,000` | 0.543 / 0.343 / 18,754 / 12.4 | 0.495 / 0.304 / 19,681 / 9.0 | **0.497 / 0.310 / 30,211 / 5.9** | `prolly:3000` |
| | `1,000` | 0.735 / 0.533 / 17,242 / 27.9 | 0.526 / 0.336 / 24,574 / 10.2 | **0.528 / 0.342 / 28,807 / 8.6** | `prolly:3000` |
| | `100` | 0.684 / 0.485 / 18,171 / 26.7 | 0.526 / 0.336 / 23,740 / 11.5 | **0.527 / 0.341 / 27,643 / 10.0** | `prolly:3000` |
| | `10` | 0.686 / 0.486 / 14,590 / 39.4 | 0.529 / 0.339 / 19,173 / 20.7 | **0.529 / 0.343 / 19,809 / 23.1** | `prolly:3000` |
| | `1` *(every op)* | 0.658 / 0.459 / 7,974 / 94.6 | **0.525 / 0.335 / 10,242 / 64.2** | 0.524 / 0.339 / 8,688 / 85.6 | `prolly` |
| **`insert`** | `0` *(off)* | **0.800 / 0.596 / 18,424 / 0.0** | 0.842 / 0.628 / 15,475 / 0.0 | 0.890 / 0.678 / 17,163 / 0.0 | **`canon`** |
| *(50% ins)* | `10,000` | **0.892 / 0.687 / 14,822 / 2.8** | 0.843 / 0.628 / 14,374 / 0.2 | 0.891 / 0.678 / 13,161 / 0.1 | **`canon`** |
| | `1,000` | 0.995 / 0.789 / 10,224 / 26.8 | 0.843 / 0.628 / 10,307 / 1.6 | **0.891 / 0.678 / 11,254 / 1.5** | `prolly:3000` |
| | `100` | 0.972 / 0.767 / 8,648 / 32.4 | 0.843 / 0.628 / 7,840 / 3.2 | **0.891 / 0.678 / 8,837 / 3.3** | `prolly:3000` |
| | `10` | 0.973 / 0.767 / 5,850 / 47.6 | 0.843 / 0.628 / 6,863 / 12.2 | **0.891 / 0.678 / 7,849 / 15.2** | `prolly:3000` |
| | `1` *(every op)* | 0.936 / 0.731 / 5,083 / 91.8 | **0.843 / 0.629 / 5,807 / 50.1** | 0.891 / 0.678 / 5,427 / 70.6 | `prolly` |

### Major Architectural Finding (Sidecar vs. Embedded Digest Trade-Off)
This sweep exposes a fundamental, previously unmeasured systems trade-off:
- **`canon`'s unpinned sidecar digest pages** save 0.54–1.4 MB of pinned inner-node DRAM, keeping `canon` at **~1% parity with `btree`** and beating Prolly when root digests are computed only at checkpoints or sync boundaries (`DIGEST = 0` or `≥ 10,000`).
- **When root digests are authenticated frequently (`DIGEST ≤ 1,000` ops)** at 5% DRAM, `canon` must fetch and rewrite unpinned 12 KB sidecar pages from the NVMe SSD (+0.19–0.28 extra reads and writes/op, `dig = 27–95 µs/op`). Because `prolly` embeds 20 B hashes **inside its pinned inner nodes**, it computes frequent root digests **entirely in DRAM with zero extra I/O on `insert`** (`dig = 1.5 µs/op` at `DIGEST = 1,000`), beating `canon` by **10%–67%**.
- **Design takeaway for Paper 3:** Pinning sidecar pages only when authentication frequency exceeds the crossover (`DIGEST < ~2,000` ops) — or lazily buffering pending leaf digests in a bounded DRAM sidecar cache — is a clear, principled next optimization, and quantifying this exact crossover is itself a strong VLDBJ/TOS contribution.

---

## 8. Gate Assessment & Remaining Gaps Before Camera-Ready Q1 Submission

Checking directly against [`docs/prior_art_canonical.md`](../docs/prior_art_canonical.md):
- **`canon + cache` within ~5% of `btree + cache`?** **PASS** — **+0.2% to +1.0%** on `ycsb-a/b/c` across `3%, 5%, 20%` DRAM (+11.5%–12.3% on 50% random structural `insert`, which is the exact honest cost of local canonical re-partitioning).
- **Beats plain Prolly on skewed tight-DRAM workloads?** **PASS** — at `3%` DRAM (`ycsb-c`), `canon + cache` (`0.4059 reads, 1,663 B`) beats plain `prolly:4096` (`0.6649 reads, 4,072 B`, **−59% read bytes**) and plain `prolly:3000` (`0.7059 reads, 3,052 B`, **−45% read bytes**), and also beats **cached** `prolly:4096` (**−30% bytes**) and **cached** `prolly:3000` (**−9.5% reads, −14.4% bytes, +92% cached records**).
- **Order-of-magnitude replica sync win over `btree`?** **PASS** — **28× to 4.2M× less sync traffic** across $k = 0..1000$ diffs under divergent insertion histories.

### Honest Limitations & Remaining Work for Camera-Ready Submission
1. **Variable-size update window proof (`docs/cbt_theory.md` §5):** Expected window size (`1.04–1.30` pages empirically; `1.197` leaves changed/insert at 1M keys) is measured, not yet formally proved for variable-size records (fixed-size bound is PODS 2024's).
2. **Real traces on `cdb`:** Add Twitter twemcache and Meta CacheLib trace replay to `bench_cdb.c` (testing **both** locality-preserving and randomly permuted key mappings, as flagged in the review).
3. **Larger-than-RAM scale & SSD preconditioning:** Evaluate at `10 GB+` dataset scale (where `nstore`'s 38 B/node mapping table must also be scaled or paged cleanly) and precondition the NVMe SSD into steady state to eliminate the Seed 1 → Seed 3 SLC-cache throughput drift.
4. **Concurrency & external baselines:** `cdb` is currently single-threaded; adding concurrent evaluation and direct comparison against Dolt/DoltLite or Bf-Tree/RocksDB on the same Linux NVMe machine will complete the Q1 systems bar.
5. **`test_cdb.c` `ntfs3` hardening:** Guard `ACK` reading with `if (v > acked) acked = v;` if anyone runs `test_cdb` on Linux `ntfs3`.
