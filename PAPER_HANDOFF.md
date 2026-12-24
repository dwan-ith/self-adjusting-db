# Paper handoff: from this repository to a Q1 journal paper

This file is for an agent that has never seen this project. It explains:
- what the project is and what has already been measured;
- the two paper options that can be pursued now, and how to choose between them;
- every task, with the files to touch, the commands to run and when the task counts as done;
- the rules the project owner requires.

Read all of it before starting. Paths are relative to the repository root `self-adjusting-db/` unless they start with `engine/`.

---

## 0. Rules from the project owner (non-negotiable)

1. **Commits and pushes:** never commit or push unless the owner asks. Work stays uncommitted. The current branch is `Frontend-integration`.
2. **Downloads:** never download anything without the owner's explicit permission. This covers source code, libraries, datasets, packages and `apt`. When asking, state the file name, source URL and approximate size.
   - Already approved and present: Twitter traces, 1 GB of Meta traces, RocksDB source, LeanStore source, WSL apt packages.
   - MSR traces need the owner to accept the SNIA license themselves.
3. **Passwords:** never enter a password. `sudo` in WSL needs the owner to type it.
4. **Deleting:** never delete user data. Deleting your own scratch databases and run copies is fine.
5. **Private data:** never send the owner's name, email or other personal details to an external service.
6. **Language:** the engine is written in **C11**. Do not move engine work to Python.
7. **Things that are settled; do not reopen them** (section 2 has the evidence):
   - The paper is about a **database / storage engine, not an in-memory index**.
   - Do not call any component "RL" or "reinforcement learning".
   - Do not put "zip-zip tree" in the title or in the contribution list.
   - Do not revive "rank = tier" (heat stored in the tree's ranks or shape) as a contribution. It is a measured negative result.
   - Do not add a learned or bandit policy (the Fixed-Share Hedge half-life learner) to the paper's engine. Adaptivity must come from fixed-decay counters, with provable bounds.
8. **Reporting:** report results honestly. Give single-run numbers as single runs, and say so when a gate fails.

---

## 1. Background in five minutes

### 1.1 Lineage

1. The project began as a Python buffer pool with a learned eviction policy (`src/`, `app/`, plus a frontend). That code is irrelevant to the paper.
2. Next came in-memory **biased zip-zip trees**: `engine/src/zipzip.c` and `engine/src/bzz.c`. Here each key's rank in the tree is biased by its access frequency.
   - The learned version visits fewer nodes than plain zip trees.
   - But it is 1.5–3.8× slower than a plain B-tree in wall-clock time, because every node visit is a cache miss.
   - Conclusion: dead as a "faster index".
3. **szz** (`engine/src/szz.c`) was the first disk engine.
   - A blocked tree with ranks taken from a hash of the key, plus a "hot bit" so hot keys sit high in the tree.
   - Its DRAM top is ancestor-closed.
   - Admission uses TinyLFU: a doorkeeper, a count-min sketch of Morris counters, and hysteresis.
   - The disk shape depended on which keys were hot, so the "canonical shape" property was lost.
   - It lost badly on clustered hotspots.
4. **szx** (`engine/src/szx.c`, header `engine/include/szx.h`) is the current disk engine, and the core of both paper options.
   - **The shape is a function of (key set, seed) only, so it is canonical (history independent).**
     - Each key's level comes from a seeded hash (geometric rank).
     - Inner levels hold keys only; the default is 6 rank bits per inner level.
     - Leaves are the runs of keys between consecutive separators, with an expected 2^5 = 32 records each.
     - Inserts and deletes use zip-tree unzip/zip, as split and merge at `szx.c:569` and `szx.c:609`.
     - The shape is never logged. Recovery is the last shadow checkpoint plus logical redo of the write-ahead log.
   - **Per-leaf record tier.**
     - Hot records are kept as clean copies in DRAM, found through a map from leaf id to bucket.
     - Admission is TinyLFU, plus a density test: a record is admitted only if it is at least κ = 8 times hotter than the average record of its leaf.
     - Updates to hot records are absorbed in DRAM and written back at checkpoint (`szx_checkpoint`, `szx.c:978`).
     - Because the tier holds only copies, **the disk tree stays canonical**.
     - This is close to Bf-Tree's "mini-page" idea (Hao & Chandramouli, PVLDB 2024). Credit it.
   - **Options:**
     - `pin_inner`: keep every inner node in DRAM. This is the "szxp" configuration, and it is the winner.
     - `rank_tier`: the "szxr" experiment, heat back in the ranks. It is a negative result.
5. **Baselines in the same harness** (`engine/src/dbt.c`, `engine/include/dbt.h`):
   - a disk B+ tree (`btree`);
   - the B+ tree with inner nodes pinned (`btreep`);
   - 2-Tree (`twotree`; Zhou, Leis et al., CIDR 2023).
   - A RocksDB adapter also exists (`engine/bench/rdb_adapter.c`, Linux only, `-DHAVE_ROCKSDB`).
6. **Storage stack** shared by all disk engines:
   - `engine/src/nstore.c`: a node store with direct I/O (`FILE_FLAG_NO_BUFFERING` on Windows, `O_DIRECT` on Linux), a GCLOCK buffer cache under a DRAM budget, and shadow-paged checkpoints;
   - `engine/src/wal.c`: a redo log with group commit.

### 1.2 The finding both papers rest on

> **Keep the on-disk tree canonical, and keep every adaptive mechanism in memory.**

Three pieces of evidence:
- Putting heat into the shape (szz, szxr) breaks canonicality and buys nothing.
- Moving heat into a DRAM-only record tier (szx) restored canonicality and gave the big win.

There is also a simple counting argument for why heat in the shape cannot win on I/O:
- A hot record costs 0 disk reads under either design.
- A cold record costs at least 1 read under either design, and a B+ tree with its inner levels in memory already achieves exactly 1.
- So reshaping the tree around popularity can only save DRAM space (more hot records per byte), not I/O count.

---

## 2. What has been measured (single runs, Windows 11, one shared SSD)

Unless noted, all runs use 2^20 records × 120-byte values (about 130 MB), 300k warm-up ops plus 300k measured ops, κ = 8 for szx, and DRAM budgets given as % of data size.

### 2.1 Factor matrix

Source: `engine/results/factor_analysis.md`, with data in `engine/results/factor_matrix.csv` and `engine/results/szx_matrix_k8.csv`. Figures are reads per op; lower is better.

| DRAM | Workload | btree | btreep | 2-Tree | szx | **szxp** | szxr |
|---|---|---|---|---|---|---|---|
| 2% | YCSB-C | 1.026 | 1.000 | 0.868 | 0.740 | **0.457** | 0.450 |
| 2% | YCSB-D | 0.592 | 1.000 | — | 0.530 | **0.477** | 0.427 |
| 2% | YCSB-E (scans, nodes) | 3.073 | 3.116 | — | 2.302 | **2.071** | 2.098 |
| 2% | YCSB-F | 1.026 | 1.500 | — | 0.785 | **0.468** | 0.690 |
| 2% | hotspot | 0.751 | 1.000 | — | 0.761 | 0.866 | 0.917 |
| 2% | uniform | 1.325 | 1.000 | — | 1.234 | **0.994** | 0.995 |
| 5% | YCSB-C | 0.586 | — | 0.417 | — | **0.358** | 0.344 |
| 5% | hotspot | **0.104** | — | — | 0.122 | 0.116 | 0.114 |
| 20% | YCSB-C | 0.393 | — | 0.341 | 0.284 | **0.285** | 0.287 |

**Wins**
- On skewed YCSB, szxp reads less than the better of btree and btreep at each budget: 54% less at 2% DRAM, 38% less at 5% and 28% less at 20%.
- Against 2-Tree it reads 47%, 14% and 17% less at those budgets.
- It writes 40–50% less on update-heavy workloads.

**Losses**
- The moving hotspot at 5% DRAM: 0.116 vs 0.104 for btree. At 2%, btree wins too (0.751 vs 0.866).
- Scans read 25–33% fewer nodes but about 35% more bytes.
- Leaves are big: about 10.6 KB per read (4,867 B per op ÷ 0.457 reads per op). That is because a lookup is more likely to land in a big leaf than a small one.

**szxr (rank = tier) vs szxp**
- Better by 1–4% on YCSB-A/B/C and by 10–15% on YCSB-D.
- Worse by 47% on YCSB-F at 2%, and by 6% on hotspot at 2%.
- Treat it as a negative result.

**Pinning the B+ tree's inner nodes**
- At 2% DRAM, btreep's pinned inner nodes plus the mapping table fill the budget, so every lookup reads one leaf (exactly 1.000).
- **The fair B+ tree baseline is the better of btree and btreep at each point.**

### 2.2 Real traces

Source: `engine/results/real_traces.csv`. It covers only the old szz, btree and 2-Tree; **szx and szxp have never been run on traces.** Figures are reads per op at 2% DRAM.

| Trace | szz | btree | 2-Tree |
|---|---|---|---|
| twitter_017 | 0.42 | 1.16 | 0.70 |
| twitter_024 | 0.45 | 0.96 | 0.65 |
| twitter_052 | 1.00 | 1.06 | 1.04 |
| meta_kv1 | **0.66** | **0.56** | — |

On meta_kv1, szz loses to the B+ tree.

### 2.3 In-memory results (why we are not writing an index paper)

From `engine/results/bench_lookup_v3.txt`, in ns per lookup:

| Workload | B-tree | Best zip-zip variant |
|---|---|---|
| Zipf 0.99 | 352 | 562 |
| Zipf 1.2 | 192 | 294 |

From `engine/results/bench_concurrent_rep1.csv`, at 8 threads in millions of ops per second:

| Structure | Throughput |
|---|---|
| zip-zip | 6.4 |
| sorted array | 23.3 |

### 2.4 Known weaknesses of the evidence

These must be fixed for any Q1 submission:
- **Scale:** only 130 MB of data.
- **Platform:** Windows only, on a disk shared with other jobs, so throughput numbers are unreliable. Rely on reads per op and bytes per op.
- **Repetitions:** 1–2 runs per point, with no confidence intervals.
- **Threads:** single-threaded only.
- **Missing baselines:** no Bf-Tree, and no canonical-structure baseline such as a prolly tree or a Merkle Search Tree.

---

## 3. The two paper options

Both are **database/storage-engine papers built on szx**, both can start now, and they share most of the infrastructure. **Option 1 is the primary target. Option 2 is the fallback**, which you switch to if a gate in section 6 fails. Option 2 is also still a credible Q1-journal paper.

### Option 1: "Canonical on disk, provably adaptive in memory"

- **Thesis:** a storage engine whose on-disk tree is canonical can also be fast, as long as all adaptivity lives in a DRAM-only layer that holds copies.
  - Canonical means two copies with the same data have the same tree, whatever order the data arrived in.
  - That gives logical-only recovery, cheap diff and sync, and Merkle verification.
  - Speed is measured by disk reads, against B+ trees, 2-Tree and Bf-Tree.
- **Contributions:**
  1. The separation rule, with evidence: the factor analysis shows that heat in the shape (szz, szxr) breaks canonicality and gains nothing, plus the counting argument.
  2. The szx engine:
     - canonical key-only inner levels pinned in DRAM;
     - a per-leaf record tier gated by the density test (credit Bf-Tree);
     - logical-only recovery.
  3. Provable adaptivity with fixed-decay counters and no learned policy: bounded migrations and convergence to a new hot set (task O1-5).
  4. Canonical features enabled by the design:
     - a Merkle root;
     - diff and sync at cost proportional to the number of changes;
     - membership and non-membership proofs.
  5. An evaluation against two kinds of baseline:
     - normal engines: B+ tree, pinned B+ tree, 2-Tree, Bf-Tree, RocksDB;
     - canonical structures: a prolly tree, and a Merkle Search Tree on a buffer pool.
- **Target journals:** IEEE TKDE, VLDB Journal, ACM Transactions on Storage, Information Systems (Elsevier). Check the current quartiles on SJR/Scimago before choosing.
- **Working title:** *Canonical on Disk, Adaptive in Memory: A History-Independent Storage Engine Faster than B+-Trees*. Keep "faster than B+-Trees" only if the scale-up confirms it.

### Option 2: "Where should heat live in a tiered storage engine?"

- **What it is:** an experimental-analysis paper. It asks whether access heat should be encoded in the tree's shape (rank = tier, biased trees) or in a cache:
  - a page cache (B+ tree);
  - pinned inner levels;
  - a separate record tree (2-Tree);
  - a per-leaf record tier (szx, Bf-Tree).
- **Thesis:**
  - Heat in the shape cannot beat "pinned inner levels plus a record cache" on I/O.
  - What's left is a DRAM-space-efficiency gap, which we measure and model.
  - The same separation also preserves canonicality.
- **Contributions:**
  1. A design-space taxonomy.
  2. One harness and storage stack for all designs, so the comparison is controlled.
  3. The counting argument turned into a predictive cost model, validated against the measurements.
  4. A factor analysis: btree → btreep → szx → szxp → szxr, plus szz, 2-Tree and Bf-Tree.
  5. Real traces, three DRAM ratios and scale-up.
  6. Guidance for designers.
- **Target venues:** Information Systems, VLDB Journal, and the PVLDB experiment & analysis track. All value controlled experimental studies.
- **Extra work beyond the shared tasks:** the cost model (task O2-1) and broader design coverage (task O2-2). It does not need Merkle hashing, diff or the prolly-tree baseline.

---

## 4. Getting started (reproduce before changing anything)

### 4.1 Environment

- **Machine:** Windows 11, 12 logical CPUs, gcc available in Git Bash.
- **WSL:** exists, but `sudo` needs the owner.
- **Disk:** about 20 GB free on C:. Each run copies a 200–300 MB database to a `_run.db` scratch file.
- **Linux machine:** the final evaluation needs a native Linux box with an NVMe drive (section 5, task S-6). Ask the owner which machine to use.

### 4.2 Build (from `engine/`, in Git Bash)

Main benchmark binary, with all engines and without RocksDB:

```bash
gcc -std=c11 -O2 -march=native -Wall -Wextra -Iinclude src/nstore.c src/wal.c src/szz.c src/dbt.c src/szx.c bench/bench_real.c -lm -o build/bench_real2.exe
```

Tests:

```bash
gcc -std=c11 -O2 -march=native -Wall -Wextra -Iinclude src/nstore.c src/wal.c src/szx.c tests/test_szx.c -lm -o build/test_szx3.exe
gcc -std=c11 -O2 -march=native -Wall -Wextra -Iinclude src/nstore.c src/wal.c src/dbt.c tests/test_dbt.c -o build/test_dbt.exe
gcc -std=c11 -O2 -march=native -Wall -Wextra -Iinclude src/nstore.c src/wal.c src/szx.c tests/test_crash_szx.c -lm -o build/test_crash_szx.exe
./build/test_szx3.exe && ./build/test_dbt.exe && ./build/test_crash_szx.exe
```

Notes on the build files:
- `test_szx` runs three passes; the environment variable `SZX_TEST_PASS` selects the first pass.
- `engine/build.ps1` and `engine/Makefile` **do not include `szx.c`**; use the commands above.
- `engine/build_linux.sh` also lacks szx. Task S-6 adds it.

### 4.3 Run the benchmark

The binary `engine/bench/bench_real.c` has two modes:

```
bench_real load <engine> <lg_n> <vsize> <base_path>
bench_real run  <engine> <lg_n> <vsize> <base_path> <budget_pct> <workload> <warm_ops> <ops> <out.csv> [alpha] [p] [sync_every] [ckpt_every]
```

**Arguments**
- Engines: `szz`, `szx`, `szxp`, `szxr`, `btree`, `btreep`, `twotree`, and `rocksdb` on Linux builds with RocksDB.
- Workloads: `ycsb-a`…`ycsb-f`, `hotspot`, `uniform`, or `trace:<path to .bin>`.
- Every run copies `<base_path>.db` to `<base_path>_run.db`, so all runs start from the same loaded state. **Two jobs must never share the same base path at the same time.**
- The CSV columns are: `engine, workload, budget_pct, n, vsize, ops, ops_per_s, mean_us, p50_us, p99_us, p999_us, reads_per_op, read_bytes_per_op, writes_per_op, write_bytes_per_op, peak_dram_mb, budget_mb, migrations, cfg`.

**Environment variables**
- `SZX_KAPPA`: default 8. **Check that it isn't set to 2 in your shell**; that already caused one wasted matrix.
- `SZX_BAND` and `SZX_LEAF_BAND`: rank bits per inner level and leaf level, defaults 6 and 5.
- `BR_DEBUG=1`: prints cache and tier statistics.

**Loaded databases** in `engine/data/`
- `L20_btree.db`: used for btree and btreep.
- `L20_twotree.db`
- `L20_szz.db`
- `L20_szx5.db` and `L20_szx5b.db`: identical copies, so two szx jobs can run in parallel.

**Traces** in `engine/data/traces/`
- `twitter_017/018/024/045/052.bin` and `meta_kv1.bin`.
- They were converted by `engine/tools/trace_conv.c`.
- Trace keys are mapped onto the database's keys through a fixed random permutation.

**Scripts** in `engine/bench/`; all are resumable, skipping rows already in the output CSV:
- `run_factor.sh`: the factor matrix.
- `run_traces.sh`: real traces. It lacks szx and szxp; task S-1 adds them.
- `run_szx.sh` and `run_real.sh`: earlier matrices.

**Reproduction check:** run the following and confirm reads per op is about 0.457, to within a few percent.

```bash
SZX_KAPPA=8 ./build/bench_real2.exe run szxp 20 120 data/L20_szx5b 2 ycsb-c 300000 300000 results/repro.csv 0.5
```

### 4.4 Documents to read first

| Document | Why |
|---|---|
| `engine/include/szx.h` | The design, described in its header comment |
| `engine/results/factor_analysis.md` | The main evidence |
| `docs/szz_theory.md` | Theory for szz. It has known errors to fix; see task S-8. |
| `docs/q1_critical_analysis.md` | An earlier critique |
| `docs/prior_art_szx.md` | Prior art for szx |
| `reports/Zip zip design coherence argument.md` | Which design pieces are forced by the goal and which are patches |
| `reports/A vs B comparison guide.md` | Earlier reading list and experiment ideas |

---

## 5. Shared tasks (both options need these)

### S-1. Run szxp on the real traces (do this first; about 1 day)

**Steps**
1. Extend `engine/bench/run_traces.sh` with `szxp` and `btreep` rows.
   - szxp: `./build/bench_real2.exe run szxp 20 120 data/L20_szx5b $pct "$w" $WARM $OPS $OUT 0.5`
   - btreep: base path `data/L20_btree`.
2. Run at budgets 2, 5 and 20%.
3. Compare szxp against the better of btree and btreep, and against 2-Tree.

**Done when:** a table in `engine/results/trace_analysis.md` gives reads per op and writes per op per trace and budget, with an honest verdict.

**Watch:** meta_kv1, where szz lost to the B+ tree. If szxp also loses there, find out why: compare key-popularity skew and value-size effects using `BR_DEBUG`.

### S-2. Statistical rigour

1. Add a `seed` argument or environment variable (`BR_SEED`) to `bench_real.c`. It should drive both the workload generator and the szx hash seed. The seed is currently hard-coded to 42.
   - The loaded database's shape depends on its seed, so load one database per seed.
2. Run 5 seeds per point.
3. Report the mean and a 95% confidence interval. Write a small script, e.g. `engine/tools/ci.py`, which may be Python because it's analysis rather than engine code.
4. On the final machine, use a dedicated disk, drop OS caches between runs, and run nothing else concurrently.

**Done when:** every number in the paper has a confidence interval.

### S-3. Leaf-size cap without breaking canonicality (about 3–5 days)

**Problem:** leaves average about 10.6 KB per read and have a heavy size tail. That causes the +35% scan bytes.

**Approach:**
- Add secondary separators chosen by content. Inside a leaf larger than `max_leaf_bytes` (try 8 KB, then 4 KB), make a key an extra boundary when a second hash h2(key) has its low j bits zero.
- Increase j until every piece fits. Being deterministic in the key set, this stays canonical, the same idea prolly trees use.
- The simpler alternative, lowering `SZX_LEAF_BAND` to 4, shrinks the average leaf but not the tail. Measure both.

**Files:** `engine/src/szx.c`, mainly split/merge, `leaf_insert_at` and `szx_put`/`szx_del`; plus a config field in `engine/include/szx.h`.

**Done when:**
- `szx_validate` passes;
- the canonical-shape test (O1-1) still passes;
- YCSB-E bytes per op is within 10% of btree;
- reads per op on point workloads is no more than 5% worse.

### S-4. Bf-Tree baseline (needs the owner's download permission)

1. Ask the owner to approve downloading Bf-Tree: Microsoft's open-source Rust implementation on GitHub. Give the repository URL and size when asking.
2. Write either:
   - a C ABI shim (Rust `cdylib` with `extern "C"` get/put/scan), plugged into `bench_real.c` as engine `bftree`; or
   - a Rust driver that replays the same workload generator output and trace files, with the same DRAM budget, direct I/O and record size.
3. Configure it with its published defaults and check them against the Bf-Tree paper. Under-tuning a baseline is the most common reviewer complaint.

**Done when:** Bf-Tree rows exist for every workload, trace and budget.

### S-5. Concurrency (needed for a credible engine paper; about 1–2 weeks)

**Minimum:**
- Multi-threaded reads with optimistic latches on nodes (version counters) for gets and scans.
- One writer thread, or a latch per leaf for writes.
- The record tier needs a concurrent hash map; one latch per bucket is acceptable.
- Counters: update from a sampled 1 in 16 accesses into per-thread buffers, drained by the writer, so that reads don't write shared cache lines.

**Benchmark:** YCSB-C and YCSB-B at 1/2/4/8/12 threads, measured against btreep with the same latching scheme.

**Done when:** a scaling plot exists and tests pass under ThreadSanitizer on Linux.

### S-6. Linux and NVMe at scale (the final evaluation)

1. Add `src/szx.c` to `engine/build_linux.sh`, and build RocksDB support (`ROCKSDB=/path`).
2. Load 2^26 to 2^28 records × 120 B (about 8–35 GB) for each engine (`bench_real load …`). Loading takes a long time; run it in the background.
3. Run with DRAM budgets of 1, 2, 5, 10 and 20%, on YCSB A–F, hotspot, uniform and all traces, with 5 seeds.
4. Record the hardware: CPU, NVMe model, kernel, filesystem, and confirm `O_DIRECT` is in use.

**Done when:** the full matrix is in `engine/results/linux_matrix.csv`, along with a summary.

### S-7. RocksDB and LeanStore

- **RocksDB:** the adapter `engine/bench/rdb_adapter.c` exists. Configure the block cache equal to the DRAM budget, turn on direct I/O for reads and compaction, and set bloom filters to 10 bits per key.
- **LeanStore:** the source is present, but building it needs `sudo` packages from the owner. Optional for Option 1; recommended for Option 2.

### S-8. Fix the theory document

`docs/szz_theory.md` has known errors. Write a corrected `docs/szx_theory.md`:
- **Rename the structure:** it is a hash-ranked blocked zip tree (related to G-trees, B-skip lists and Merkle Search Trees), not a zip-zip tree.
- **History independence:**
  - For szz, it holds only relative to (keys, hot set, seed).
  - For szx, it holds relative to (keys, seed), but only for the logical shape. Node ids and file offsets are not canonical.
- **The "≈1 I/O" corollary** fails when gaps between separators are size-biased or clustered. A lookup lands in a leaf with probability proportional to its size, so the expected size of the leaf read is about twice the average.
- **Theorem 5** (update cost) must also count the neighbours' paths.
- **Lemma 4** misses the node at the root of each gap and the Θ(B log n) maximum node size.

---

## 6. Option 1 tasks, with gates

### Gate G1 (end of week 1): canonical shape plus prior work

**O1-1. Test that the shape is canonical**

1. Add `uint64_t szx_shape_hash(szx *db)` to `szx.c` and `szx.h`.
   - It walks from `db->root`.
   - For each node it hashes the level, the key array and the children's hashes in order.
   - For leaves it hashes keys and values.
   - **It must not include node ids, capacities or file offsets.**
   - Call `szx_checkpoint` first so dirty hot copies are written back.
2. Write `engine/tests/test_canonical.c`.
   - Using the same seed, build database A by inserting keys 0..N−1 in sorted order.
   - Build database B with the same keys in random order. Interleave gets on a different hot set, so the record tier differs, and delete and re-insert 20% of the keys.
   - Build database C in reverse order, with puts that overwrite values and then restore them.
   - Checkpoint all three and compare shape hashes.
   - Then close and reopen one of them, and also crash it (`szx_crash`), recover, and compare again.
   - Run with N ∈ {10^3, 10^5, 10^6}.
3. **Pass:** all hashes are equal.
   - If they aren't, find where history leaks into the shape and fix it.
   - Likely suspects: `set_cap`/`reserve` slack is fine because capacities aren't hashed. Look for split or merge edge cases and separator handling in `sep_insert`/`sep_erase`.

**O1-2. Prior-work check (reading)**

Read the abstract, contributions and evaluation of each work below. Write one line per work in `docs/prior_art_canonical.md`: what they claim, and what is left for us. **Verify every citation detail before using it.**

| Work | What to check |
|---|---|
| ForkBase / SIRI (Wang et al., PVLDB 2018) | **Critical.** Does SIRI already include a hash-ranked tree with a buffer cache, competitive I/O under limited DRAM, and logical recovery? |
| Merkle Search Trees (Auvolat & Taïani, SRDS 2019) | They use the same hash-level mechanism as szx's ranks. Our difference: a disk engine, a buffer and record tier, recovery, performance. |
| Prolly trees (Dolt documentation and blog) | Their reported performance against B-trees. |
| B-treap (Golovin, ICALP 2009); Naor & Teague (STOC 2001) | Theory of uniquely represented / history-independent structures. |
| QMDB (2025), LETUS (SIGMOD 2024) | Verify these details before citing. Are they canonical, and how fast are they? |
| Bf-Tree (PVLDB 2024), 2-Tree (CIDR 2023), LeanStore (ICDE 2018), TinyLFU (Einziger et al., ACM TOS 2017) | Credit for the record tier, caching and admission. |

**G1 decision**
- If O1-1 passes and O1-2 leaves a clear gap ("canonical *and* fast under limited DRAM, with caching and recovery"), continue with Option 1.
- Otherwise switch to Option 2. Its canonicality section shrinks to a remark.

### Gate G2 (end of week 3): what does Merkle hashing cost?

**O1-3. Merkle hashing**

1. Add a 32-byte hash to every node's header.
   - Leaf hash: H(keys ‖ values).
   - Inner hash: H(level ‖ keys ‖ child hashes).
2. **Design decision to measure:** where child hashes live.
   - **(a)** Inside inner nodes. Simple, but it grows the pinned DRAM per child by 32 B. That eats directly into szxp's advantage.
   - **(b)** In a per-inner-node side array that isn't pinned. Saves DRAM, but costs reads when hashes are recomputed.
   - Measure both and report the DRAM growth.
3. **When to hash:**
   - **eager:** on every write, along the path;
   - **lazy:** mark the path dirty and recompute at `szx_checkpoint`. The root hash is then defined at checkpoints.
   - Measure both.
4. **Hash function:** any third-party hash library (BLAKE3, xxHash) is a download and needs permission. A self-written SHA-256 or SipHash is fine for a prototype, but report which one was used.
5. Add `szx_config.merkle` and `szx_config.merkle_lazy`, plus `szx_root_hash()`.
6. Extend O1-1: the root hashes of A, B and C must be equal.

**G2 measurement:** szxp with and without hashing, on YCSB-A, B, C and F at 2% and 20% DRAM, 3 seeds.

**G2 decision**
- **Pass:** throughput and p99 latency within 10%, and reads per op within 3%.
- **Between 10% and 25%:** try lazy hashing and option (b).
- **Above 25% after both:** switch to Option 2.

### Gate G3 (end of week 5): beat canonical structures, and make the features work

**O1-4a. Canonical baselines on the same storage stack**

1. **MST-on-buffer-pool:** szx with the record tier off and inner nodes not pinned. Use `szx_set_hot_share(db, 0)` and `pin_inner = false`; add a `szxmst` engine name in `bench_real.c`.
   - This is roughly what a Merkle Search Tree is on disk.
2. **Prolly tree:** new `engine/src/prolly.c` and `engine/include/prolly.h`, on `nstore`.
   - Chunk boundaries come from a hash over each entry, with a minimum of 1 KB, a target of 4 KB and a maximum of 16 KB.
   - Inner levels are built the same way over (first key, child id) entries.
   - Add engine `prolly` with get, put, del and scan, plus a test file.
   - Use the same DRAM budget and page cache.

**O1-4b. Diff, sync and proofs**

1. Add `size_t szx_diff(szx *a, szx *b, diff_fn cb, void *ctx)`.
   - Walk both trees by key range, skipping any subtree pair whose hashes are equal.
   - Where node boundaries differ, recurse on the overlapping key ranges; this works because both shapes are canonical.
   - Emit (key, value in a, value in b) differences.
2. Add a sync helper: apply the differences from a to b.
3. Add `szx_prove(db, key, buf)` and a stand-alone `szx_verify(root_hash, key, proof)`.
   - The proof is the path of nodes with their sibling hashes.
   - Cover non-membership through neighbouring keys.

**Benchmarks** for O1-4b, on a database of 10^6 keys:
- **Diff:** change k random keys for k from 1 to 10^5, then measure nodes read and time. Compare against a full scan of a B+ tree and against the prolly tree's diff.
- **Proofs:** measure proof size and verification time.

**G3 decision**
- **Pass:**
  - szxp reads at least 20% less than both canonical baselines on skewed workloads;
  - diff cost grows roughly with k·log n, not n.
- **Fail:** if prolly or MST-on-buffer-pool reach szxp's performance, the paper loses its main claim. Switch to Option 2.

### O1-5. Provable adaptivity with fixed decay (the theory section; no learner)

szx already uses a fixed decay window (`half_life`; 0 means 10× capacity) and has **no learned policy**. Keep it that way. Write the following in `docs/szx_theory.md`, then measure the empirical counterpart of each.

| Result | Statement | How to measure it |
|---|---|---|
| **L1 Counter accuracy** | The Morris counters in the count-min sketch have bounded relative error under periodic halving. Cite Morris (1978), Flajolet (1985) and count-min (Cormode & Muthukrishnan, 2005). | — |
| **L2 Bounded migration** | With hysteresis margin h and decay period W, a record whose true access rate is stable changes tier at most a small constant number of times per period, with high probability. | The `migrations` column per op against the bound. |
| **L3 Convergence** | After a popularity shift, a record whose new rate is above the admission threshold is admitted within O(W) accesses. Records that became cold leave within O(W). | Time-series hit rate after a hotspot shift. |
| **L4 Density test** | The κ test admits a record only when its saving per DRAM byte exceeds its leaf's. This bounds the DRAM wasted on records whose heat a cached page would already capture. | — |
| **L5 Counting argument** | Under any design whose inner levels are resident, the expected reads per op are at least the cold-miss probability, and at most that plus a small term. Heat in the shape changes only the hot-set capacity per byte. | szxr ≈ szxp in the data. |

### O1-6. Option 1 paper outline

1. **Introduction.** Canonical storage is needed for diff, sync, verification and replica identity, but it is slow. The one-sentence insight is "canonical on disk, adaptive in memory". List the contributions.
2. **Background and design history.**
   - Zip trees and hash ranks give canonical shape.
   - The project's path: biased zip-zip → szz → szx → szxr, with the negative result.
3. **The szx design.**
   - Canonical key-only inner levels.
   - Leaves, plus the leaf cap.
   - The record tier, the density test and TinyLFU, credited.
   - Write-back and checkpoint.
   - Logical-only recovery.
4. **Merkle layer, diff, sync and proofs.**
5. **Analysis:** L1–L5, plus the corrected structure theory from S-8.
6. **Evaluation.**
   - Setup and the statistics method.
   - The factor analysis.
   - Normal-engine baselines.
   - Canonical baselines.
   - Traces, DRAM sweep and scale.
   - Concurrency.
   - Hashing cost.
   - Diff and sync.
   - Recovery time.
   - Losses, presented honestly: hotspot, scans, uniform.
7. **Related work:** canonical and history-independent structures, buffer and record caching, learned and adaptive indexes, zip and zip-zip trees.
8. **Limitations and conclusion.**

---

## 7. Option 2 tasks

Option 2 needs S-1 to S-4, S-6 and S-8 from section 5. S-5 (concurrency) is optional. It does not need O1-3 or O1-4.

### O2-1. Predictive cost model (about 1 week)

1. **Model:**

   E[reads/op] ≈ P(record miss) × (1 + E[inner-level misses]) + P(leaf-page miss | record miss) × …

   - Make it precise per design, using the hot-set capacity C(design, DRAM) and the trace's popularity curve.
2. **Measure each design's capacity:** bytes per cached hot record and per pinned inner node, using `ns_pinned_bytes`, `ns_overhead_bytes` and `szx_dram_bytes`.
3. **Compute the popularity curve:** use the empirical popularity CDF of each workload and trace (`trace_conv` can output it; add a flag).
4. **Done when:** the model predicts measured reads per op within about 10% for btree, btreep, 2-Tree, szxp and szxr across budgets. Wherever it misses, the explanation becomes a finding.

### O2-2. Design coverage

- Include szz as heat in the shape with a hot class, szxr as heat in the ranks, and the `sim_tier` simulation results (`engine/bench/sim_tier.c`) as supporting evidence.
- Add Bf-Tree from S-4, and LeanStore if the owner can do the `sudo` setup.
- Optionally add a "biased B+ tree": hot records moved to a top-level node. That isolates heat in the shape from the zip-tree mechanics.

### O2-3. Option 2 paper outline

1. **Introduction.** The question: where should heat live? The answer: in a cache, never in the shape, and why.
2. **The design space and taxonomy.**
3. **The cost model and the counting argument.**
4. **The unified harness and storage stack.**
5. **Factor analysis.**
6. **Traces, DRAM sweep and scale.**
7. **Model validation.**
8. **Side effect:** shape-free heat keeps trees canonical, which enables logical recovery. This is a short section.
9. **Guidelines, limitations and related work.**

---

## 8. Timeline

| Week | Option 1 | Option 2 |
|---|---|---|
| 1 | S-1, O1-1, O1-2 → **G1** | S-1, O2-1 starts |
| 2–3 | O1-3 → **G2**, S-2 | S-2, S-3, O2-1 |
| 3–5 | O1-4a/b → **G3**, S-3 | S-4, O2-2 |
| 5–7 | S-4, S-5, O1-5 | S-6 preparation, model refinement |
| 7–10 | S-6, S-7 | S-6, S-7 |
| 10–12 | Write the paper (O1-6) | Write the paper (O2-3) |

If a gate fails in Option 1, all completed shared tasks carry over to Option 2 unchanged.

---

## 9. Pitfalls already hit (avoid repeating them)

- **`SZX_KAPPA=2` left set** in the environment silently changed a whole matrix. Print the configuration column and check it.
- **Two jobs on the same database base path** fail with "copy … _run.db failed". Use separate copies (`L20_szx5`, `L20_szx5b`).
- **Bounds checks:** `lh_n` (szx's per-leaf counter arrays) can be larger than the store's node count. Bound any loop by `ns_node_slots`, and sample cached leaves with `ns_sample_cached`.
- **Small DRAM budgets:** pinned inner nodes plus side structures can use the whole budget. Check `peak_dram_mb ≤ budget_mb` in every row.
- **Transient failures:** a script exit on the first try is not necessarily a bug. Rerun the single step manually before debugging; one transient failure has already happened.
- **Throughput on Windows** with a shared disk is noise. Do not put it in the paper.
- **Tests:** after any change to `szx.c`, run `test_szx3`, `test_crash_szx`, `szx_validate` and, once it exists, `test_canonical`.

---

## 10. What "done" looks like

- **Option 1:**
  - G1–G3 all pass;
  - every claim in the outline is backed by a confidence-interval number from the Linux NVMe runs at 8+ GB;
  - Bf-Tree, RocksDB and the prolly tree are included;
  - the theory document is corrected;
  - the draft follows O1-6.
- **Option 2:**
  - the model is validated across designs and traces;
  - the full design space is measured on Linux at scale;
  - the draft follows O2-3.
- **Both:** report status to the owner at every gate with the numbers. Do not commit unless asked.
