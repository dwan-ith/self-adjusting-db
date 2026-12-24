# Self-Adjusting Buffer Cached Database: critical analysis and the route to a Q1 paper

Branch audited: `Frontend-integration` @ `7a6a69a`. New code from this pass is in [`engine/`](../engine) (C11).

---

## 0. Verdict

| Question | Answer |
|---|---|
| Is the current repo publishable in a Q1 venue? | **No.** It is a well-built course project and demo. It is not a research artifact. |
| Is it a "new kind of database"? | **No.** It is a buffer-replacement policy (an expert-selection variant of LeCaR/CACHEUS) with a Python demo SQL layer on top. |
| Does it use zip-zip trees? | **No.** Every tree in `src/cache/zip_zip_tree.py` is a single-rank **zip tree**, and the base class is closer to a treap with unbounded rank growth. |
| Is "RL zip-zip tree" the new idea the chat log claims it is? | **Mostly no.** Biased zip-zip trees already exist (Gila–Goodrich–Tarjan 2023), learned-frequency tree priorities already exist (Lin et al. ICML 2022; Chen et al. ICML 2025), and record-granularity hot/cold tiering already exists (2-Tree, CIDR 2023). |
| Is there a defensible new contribution nearby? | **Yes, but it is narrower.** One biased zip-zip tree whose rank is *also* the storage tier ("rank = tier"). It needs no second index and no migration protocol, its writes are rare and bounded, and its reads never write. Section 4 states this precisely, and section 5 has the first measurements. |

Everything below supports those five lines. Wherever the evidence goes against us, I say so.

**Status, Dec 2026: the real engine is built and measured (§6).**
- szz runs as a disk storage engine: direct I/O, a buffer manager under a DRAM budget, a redo log, shadow-paged checkpoints, and recovery that survives a process kill with no lost acknowledged writes. A disk B+-tree and a 2-Tree re-implementation run on the identical stack; a RocksDB adapter is built.
- **Where szz wins:** scattered skew at small budgets (40% fewer reads than a B+-tree at 2% DRAM) and range scans (half the reads of the B+-tree and 2-Tree).
- **Where it loses:** spatially clustered hotness (moving hotspot, YCSB-D), uniform access, and throughput generally. Its nodes are large and variable, and its inner levels carry whole records (§6.3–6.4).
- Theory (canonical shape, ancestor closure, depth, node size, migration, selector regret) is in [`docs/szz_theory.md`](szz_theory.md).
- Earlier in-memory and simulation results (§5) still stand, but the real system shows they overstated the advantage.

---

## 1. Audit of the current code (what a reviewer will find)

### 1.1 The tree is not a zip-zip tree

| # | Where | Problem | Why it matters |
|---|---|---|---|
| A1 | `src/cache/zip_zip_tree.py:45-50`, `_Node.rank` | Each node has **one** geometric rank. A zip-zip tree (Gila, Goodrich, Tarjan, WADS 2023) uses a **pair** of ranks: geometric r1 and a uniform tie-breaker r2, compared lexicographically. | With one rank this is a zip tree. The title claim is false as written. |
| A2 | `zip_zip_tree.py:2-5` | Credits the "Zip-Zip Tree" to Tarjan, Levy, Timmel 2021. That paper introduces **zip trees**. Zip-zip trees are Gila, Goodrich, Tarjan 2023. | Wrong citation on the paper's core concept. A reviewer will reject on this alone. |
| A3 | `zip_zip_tree.py:168-184` | The base class inserts recursively with rotations and breaks ties with a **coin flip**. Zip trees insert by *unzipping*, with a deterministic tie rule (smaller key above). | This is a treap-like structure, not a zip tree. |
| A4 | `zip_zip_tree.py:118-124` | On every hit, `rank += 1` with probability ½, with no upper limit. | Ranks stop being geometric (rank ≈ hits/2). The O(log n) depth guarantee no longer holds, and the hot path does a delete and a reinsert. |
| A5 | `zip_zip_tree.py:72`, `_node_map` | All lookups go through a Python `dict`. The tree is never searched. | For lookup the tree is dead weight. Section 1.2 covers what it is used for instead. |

### 1.2 The tree does nothing an O(1) structure couldn't do

| # | Where | Problem |
|---|---|---|
| B1 | `zip_zip_tree.py:363-365` | The RL cache keys the tree by `(access_count << 52) \| (last_access << 24) \| page_id`. That makes the tree a **priority queue** (LFU with an LRU tie-break). Ranks are random, so the tree's shape carries no information. A binary heap or an O(1) LFU bucket list picks exactly the same victims. This is the "Test 2 fails" point from turn 17 of the chat log, and it is decisive. |
| B2 | same | `last_access` is masked to 28 bits, so ordering silently breaks after 2²⁸ accesses. `page_id` is masked to 24 bits, which collides with MiniDB ids `(table_id << 16) \| page_no` once `table_id ≥ 256`. |
| B3 | `zip_zip_tree.py:524-528` | Every hit pays an O(log n) delete and reinsert. ARC and LRU pay O(1). |

### 1.3 The "RL" is not RL, and it isn't new

| # | Where | Problem |
|---|---|---|
| C1 | `src/ml/rl_agent.py` | This is **Hedge / multiplicative weights over 2 experts**: online learning with expert advice. There is no state, no transition model and no state-conditioned policy. Calling it RL invites an easy rejection. Call it *online learning* (or "regret-driven expert selection"). |
| C2 | same | The direct prior art is **LeCaR** (Vietri et al., HotStorage 2018): LRU vs LFU experts, ghost-list regret, multiplicative weights. Next is **CACHEUS** (Rodriguez et al., FAST 2021). The "full-information" twist is the only delta. |
| C3 | `rl_agent.py:320-331, 364-384` | The "counterfactual" feedback is **biased**. The victim the other expert would have chosen stays in the cache, so the future it is charged against is the chosen expert's future. No regret bound is stated or proven. |
| C4 | `rl_agent.py:138-146`, `:49-50`, `:210` | `learning_rate=0.45`, `discount_base=0.005`, `gate_threshold=0.35`, sketch reset `10·capacity`, scan threshold `max(8, cap/4)`. These were tuned on the same synthetic workloads they are scored on, i.e. **tuned on the test set**. |

### 1.4 The evaluation would not survive review

| # | Problem |
|---|---|
| D1 | The scale is tiny: 2,000 pages, cache of 128, 10,000 requests. The whole trace fits in an L2 cache. |
| D2 | The traces are synthetic and the authors chose them. In `src/workload/generator.py:60-80` the Zipf rank **is** the page id, so page 0 is always hottest and hot pages are adjacent. `changing_hotspot` uses fixed, non-overlapping blocks. |
| D3 | The headline wins are about one percentage point. `changing_hotspot` is 47.38 ± 0.24 vs ARC 46.32 ± 0.27, on a workload designed to show adaptation. `mixed` is a tie. On `zipfian` and `hot_page`, LRU-K and W-TinyLFU are equal or better (CSV rows 15-24). |
| D4 | No **Belady/OPT** upper bound. The 4.14% on `sequential` is scan bypass, and it is still below what OPT achieves there (≈ cache/n = 6.4%). |
| D5 | Missing modern baselines: **S3-FIFO** (SOSP '23), **SIEVE** (NSDI '24), LeCaR, CACHEUS, LHD, LIRS, CLOCK-Pro, 2Q. |
| D6 | Throughput is measured in Python, so it measures the interpreter. "Effective throughput" is *calculated* from an assumed disk latency, not measured. |

### 1.5 MiniDB is a demo, not a database contribution

`app/minidb/storage.py` stores each page as JSON (`:149-163`). The primary-key index is a dict inside `catalog.json` (`:88`), outside the buffer pool. There is no WAL, no crash recovery, and no concurrency control. That is fine for the examiner demo, and it should stay as the demo. It contributes nothing to the paper.

---

## 2. The "new kind of DB" claim against the literature

Before any more building, a reviewer will check the following. The chat-log proposal (turns 16-19: "RL-assigned r1", "hot strata in RAM, cold base on NVMe") overlaps all of it:

| Prior work | What it already does | What's left for us |
|---|---|---|
| **Gila, Goodrich, Tarjan, "Zip-zip Trees", WADS 2023** ([arXiv 2307.07660](https://arxiv.org/abs/2307.07660)) | Defines zip-zip trees, **biased zip-zip trees** (expected depth depends on weight/total weight), O(log log n)-bit ranks, strong history independence, and partial persistence in O(n) space. | "Put the access weight into r1" **is** their biased zip-zip tree. We may not claim it. We can *use* it. |
| **Lin, Luo, Woodruff, "Learning-Augmented BSTs", ICML 2022** ([arXiv 2206.12110](https://arxiv.org/abs/2206.12110)) | Treap priorities taken from a frequency oracle, robust to oracle noise. | "ML/RL-chosen ranks" is taken. |
| **Chen, Cao, et al., "On the Power of Learning-Augmented Search Trees", ICML 2025** ([arXiv 2211.09251](https://arxiv.org/abs/2211.09251)) | Composite priority from **log of predicted frequency**, static optimality, **dynamic predictions**, and a **B-tree extension for disk**. | **This is the most dangerous prior work.** It already contains "log-frequency rank + disk B-tree". We must cite it, compare against it, and differentiate on systems properties (below), not on the idea. |
| **Zhou, Yu, Graefe, Stonebraker, "2-Tree", CIDR 2023** ([PDF](https://www.vldb.org/cidrdb/papers/2023/p57-zhou.pdf)), plus the Tiered-Indexing follow-up (VLDBJ 2025) | Record-granularity hot/cold split: a hot top tree and a cold bottom tree, with records migrating between them. Up to 15× memory utilization and 1.7× throughput on skewed data. | "Hot records in RAM, cold in pages, at record granularity" is taken. Their design uses **two** indexes plus a migration protocol, and that is our opening. |
| Anti-Caching (H-Store, VLDB 2013), Siberia (Hekaton), LeanStore (ICDE 2018), Umbra (CIDR 2020) | Hot/cold separation, pointer swizzling, variable-size pages. | These are the baselines and framing for any "new storage engine" claim. |

**Conclusion:** "a database built on an RL zip-zip tree" is not new enough as an *idea*. The contribution has to be a **specific structural property** that the prior systems lack, backed by measurements.

---

## 3. What can honestly be called new

### Thesis: in a biased zip-zip tree, *rank is tier*

Ranks are heap-ordered: a parent's rank pair is at least its child's, so the parent's r1 is at least the child's r1. So for any threshold τ:

> **The set `{x : r1(x) ≥ τ}` is closed under taking ancestors.** It is always a connected top subtree containing the root.

Combine that with biased ranks `r1 = Geometric(½) + bias(x)`, where `bias = ⌊log₂(relative access weight)⌋`:

1. **One index, two tiers, no migration protocol.** The DRAM tier is the top of the tree, `r1 ≥ τ`. Each subtree hanging below the boundary is the disk tier and is packed into pages. In a zip tree a subtree under a rank-r node has an expected size of about 2^r, so τ ≈ log₂(records per page) makes each fringe subtree about one page. 2-Tree needs two trees and a migration protocol. Here, promotion is a single **re-rank**: one zip on one root-to-node path plus one unzip.
2. **Bounded migration.** A record's bias changes only when its decayed frequency crosses a power of two. That gives O(log f) promotions per record over its lifetime, not one per access. This is measured below (`restructure%`).
3. **Reads never write.** A lookup changes the tree only when a bias crosses a power of two. Splay trees rotate on every access. So zip-zip reads can be **optimistic and lock-free**, and splay reads cannot (see the concurrency benchmark).
4. **Why zip-zip and not a treap.** Reviewers will ask this. Treaps also reach 1.39 log₂ n. Zip-zip trees add three things: ranks fit in **O(log log n) bits**, so they pack into a record header; insert and delete are **rotation-free** single-path zip/unzip, which makes latch coupling and optimistic lock coupling simple; and the tree is **strongly history independent** for fixed ranks, so its shape is a pure function of `(keys, ranks)`. That last property means recovery can rebuild page images deterministically from the logged records and ranks, so structural changes need no logging. That is a real recovery simplification, and it still has to be shown.
5. **Learning, honestly named.** The open learning problem is not "choose which expert evicts". It is **choosing the decay half-life online**. A short half-life adapts quickly but restructures on noise; a long one is stable but stale (section 5 shows exactly this tradeoff). Hedge over a small set of half-lives is a legitimate, analyzable *online learning* component. It reuses what you built in `rl_agent.py`, under its correct name.

Items 1–4 have not yet been checked against the treap/B-tree tiering literature, beyond the papers listed above. **Phase 0 below is a mandatory novelty search before writing.**

---

## 4. What was built in this pass (`engine/`, C11)

| File | Contents |
|---|---|
| `engine/include/zipzip.h`, `engine/src/zipzip.c` | **Real zip-zip tree**: rank pair `(r1, r2)` packed into a `uint64`, iterative unzip insert and zip delete following the Tarjan–Levy–Timmel pseudocode, and **no hash map**, so every lookup searches the tree. Four modes share the same code for fair comparison: `ZIP` (the old structure, as a baseline), `ZIPZIP`, `BIASED` (static weights), and `LEARNED` (decayed per-node frequency, relative-weight bias, lazy promotion, amortized demotion sweep). |
| `engine/src/splay.c` | Top-down splay tree baseline. |
| `engine/include/bzz.h`, `engine/src/bzz.c` | **Blocked zip-zip tree** (the engine core, Phase 2). The biased zip-zip tree is contracted by rank band, level = ⌊r1 / b⌋, so each node is a sorted array of the keys of one level lying between two consecutive higher-level keys. That is about 2^b − 1 keys per node (b = 5 gives about 31). Node membership depends only on (keys, r1), so the blocked tree is still uniquely represented. Split and merge are the multiway analogues of unzip and zip. Learned mode: integer **Morris log counters** with epoch decay, **sampled** increments, and quarter-doubling bias resolution. A lookup writes only when its counter increments, and restructures only when the key's *level* changes. **Hot class** for tiering: rank = (hot bit, geo + bias). β is re-fitted every sweep to a hard DRAM capacity, with hysteresis. Optional **cold-key sketch**: a decayed count-min sketch of Morris counters in DRAM, so lookups never write cold records. Optional **online half-life selection** by miniature simulation with Hedge and fixed share (§5.7). |
| `engine/include/btree.h`, `engine/src/btree.c` | In-memory B+-tree (32 keys per node): the competitor every DB reviewer expects. |
| `engine/bench/sim_tier.c` | Phase-4 **I/O-model simulation** of tiering under a DRAM budget: B+-tree + LRU pool, a tuned 2-Tree approximation, rank = tier variants, and an ideal static record cache. |
| `engine/tests/test_zipzip.c` | 400k-op randomized differential tests for all binary modes, and for the blocked tree at bands 1/3/5 (static, learned, hot class with fixed β, hot class under a capacity, and hot class with the cold sketch), against a reference map. Every 2,000 ops it validates BST order, level heap order, level = f(rank), size, bias histogram = stored biases, hot count, and **hot set ≤ capacity**. Property tests: zip-zip is shallower than zip; a heavy key sits near the root; learned modes promote and later demote a hot key; the B+-tree is correct. **All pass.** |
| `engine/bench/bench_lookup.c` | Search cost, single thread: 2²⁰ keys, 4 workloads, 3 seeds, warm-up and steady state reported separately. Popularity is scattered across the key space. |
| `engine/bench/bench_concurrent.c` | Read scaling over 1–8 threads: zip-zip lock-free vs splay under a mutex. |
| `engine/Makefile`, `engine/build.ps1` | `.\build.ps1` builds and tests; `.\build.ps1 -Bench` also runs the benchmarks. |

One design bug surfaced along the way, and it is worth knowing about. The first learned bias used *absolute* frequency, so a hot key had to outweigh all n cold keys combined before it reached the root (it got stuck at depth 8). Biased-tree depth is O(log(W/w)), so the bias must be **relative**: `⌊log₂(f·n/W)⌋`, where W is the total decayed access mass. A key at the average rate then gets bias 0, and a uniform workload degenerates to a plain zip-zip tree, as it should.

---

## 5. Measured results

Setup: Intel i5-13420H (4P+4E cores), Windows 11, gcc 14.1 `-O2 -march=native`; n = 2²⁰ keys; 2M lookups per run; 3 seeds; **steady state** = second half of each run. Raw CSVs are in `engine/results/`. "visited" means nodes touched per lookup (search cost). "restruct%" means the share of lookups that changed the tree's shape.

### 5.1 Single thread, learned half-life = n

| workload | metric | zip (old design) | **zip-zip** | biased (offline oracle) | **learned** | splay | sorted array |
|---|---|---:|---:|---:|---:|---:|---:|
| uniform | visited | 27.52 | **25.19** | 25.12 | 25.23 | 27.07 | 19.00 |
| | ns | 1519 | 1393 | 1296 | 1735 | 1611 | **330** |
| | restruct% | 0 | 0 | 0 | 2.0 | 100 | 0 |
| zipf 0.99 | visited | 27.79 | 25.92 | **18.07** | 18.47 | 17.39 | 18.92 |
| | ns | 1073 | 962 | 550 | 1014 | 598 | **296** |
| | restruct% | 0 | 0 | 0 | **1.4** | 99.3 | 0 |
| zipf 1.2 | visited | 29.49 | 26.88 | 11.29 | 12.41 | **10.25** | 18.80 |
| | ns | 559 | 463 | 253 | 497 | 225 | **186** |
| | restruct% | 0 | 0 | 0 | **0.5** | 95.0 | 0 |
| hotspot | visited | 27.73 | 25.48 | 22.87 | 24.22 | **19.10** | 18.99 |
| | ns | 1330 | 1362 | 846 | 1500 | 512 | **323** |
| | restruct% | 0 | 0 | 0 | 11.7 | 100 | 0 |

### 5.2 Half-life sensitivity (learned, half-life = n/16)

| workload | visited (n → n/16) | restruct% (n → n/16) |
|---|---|---|
| uniform | 25.23 → 25.68 | 2.0 → **68.7** |
| zipf 0.99 | 18.47 → 18.28 | 1.4 → 24.6 |
| zipf 1.2 | 12.41 → 12.62 | 0.5 → 8.6 |
| hotspot | 24.22 → **21.57** | 11.7 → 26.4 |

### 5.3 Concurrent reads, zipf 0.99 (Mlookups/s; mean of 2 runs after one discarded warm-up run)

| threads | 1 | 2 | 4 | 8 |
|---|---:|---:|---:|---:|
| zip-zip (lock-free reads) | 0.80 | 1.83 | 3.21 | 6.48 |
| **biased zip-zip (lock-free reads)** | 1.50 | 2.58 | 6.09 | **10.97** |
| splay (global mutex) | 1.62 | 0.94 | 0.89 | 0.89 |
| sorted array (static) | 4.14 | 8.87 | 16.70 | 24.42 |

### 5.4 What these numbers say

**Supports the thesis**
- **Zip-zip vs zip:** about 8–9% fewer nodes visited on every workload (25.2 vs 27.5 on uniform), consistent with the theory. The old design (zip) is strictly worse.
- **The learned bias works as a search-cost mechanism.** Against plain zip-zip it cuts visits by 29% (zipf 0.99) and 54% (zipf 1.2), and it comes within 0.4–1.1 nodes of the *offline oracle* without seeing the future.
- **Restructuring is rare.** At half-life n, learned restructures on 0.5–2% of lookups on stationary workloads. Splay restructures on 95–100%.
- **Read scaling.** Lock-free biased zip-zip reads scale 7.3× from 1 to 8 threads and beat the splay tree by **12×** at 8 threads. The splay tree *loses* throughput as threads are added, because every lookup is a write. Single-threaded, splay is faster on zipf, so this advantage exists only with concurrency.

**Goes against us, and has to be in the paper**
1. **Pointer chasing dominates wall-clock time.** A plain sorted array (binary search) beats every tree, single-threaded and at 8 threads. Even with the oracle, the biased tree is 1.4–3.9× slower than the array. A node-per-record binary tree is not competitive in time. That makes **Phase 2 (blocking into cache-line nodes)** a requirement, not an optimization.
2. **The learned mode costs time.** It is 1.8–2× slower than the oracle, despite similar visits, because of `exp2` plus a write to the node's counter on every lookup. Phase 1 must remove that per-lookup write.
3. **Adaptation trades off against noise.** On `hotspot` (phases of about 250k ops), a half-life of n is too slow (24.2 visits, versus 19.1 for splay). A half-life of n/16 adapts better (21.6) but restructures on 69% of uniform lookups. No single half-life wins. That is exactly the problem the online-learning component (Hedge over half-lives) has to solve. It turns the weakness into the paper's learning contribution, but **it is not solved yet**.
4. **Splay wins single-threaded on skew and shifting hotspots.** Its claim to fame (static optimality and working-set adaptation) holds here. Our case against it is concurrency, plus the storage-tiering property. It is not raw single-thread speed.
5. Static structures (sorted array, B+-tree) are the real competitors. A sorted array has no updates, though, and the next baselines must include B+-trees with inserts and a DRAM budget.

### 5.5 Blocked zip-zip tree vs B+-tree (Phase 2), single thread

Same setup as 5.1 (clean run, nothing else on the machine, `results/bench_lookup_v3.csv`). Band b = 5. The ratio is ns per lookup relative to the in-memory B+-tree (32 keys per node).

| workload | B+-tree ns | **bzz** (plain) | bzz oracle | **bzz learned** | nodes visited (B+ / bzz / oracle / learned) | learned writes% / restruct% |
|---|---:|---:|---:|---:|---|---|
| uniform | 285 | 1.54× | 1.36× | 1.86× | 5 / 4.27 / 4.26 / 4.30 | 12.4 / 0.38 |
| zipf 0.99 | 352 | **1.34×** | **1.03×** | 1.60× | 5 / 4.30 / 3.56 / 4.08 | 6.3 / 0.18 |
| zipf 1.2 | 192 | **1.25×** | **0.78×** (faster) | 1.53× | 5 / 4.32 / 2.34 / 3.11 | 2.6 / 0.07 |
| hotspot | 346 | 1.54× | 1.54× | 1.86× | 5 / 4.30 / 4.41 / 4.28 | 10.7 / 0.22 |

What it shows:
- **Blocking fixed the pointer-chasing problem.** The binary trees were 3–5× slower than a B+-tree. The blocked zip-zip tree is 1.25–1.54× slower, and with oracle weights it **beats the B+-tree on zipf 1.2**. It visits *fewer* nodes than the B+-tree on every workload. The remaining gap is per-node cost: variable-size nodes, metadata interleaved with keys, and no SIMD search.
- **Phase 2 gate (≤ 1.5× on skewed reads):** plain bzz passes on zipf 0.99 and 1.2, and is borderline on hotspot (1.54×). **Learned does not pass (1.53–1.86×).** Counter sampling cut lookup writes from 75–100% (binary learned) to 3–12%, but the learned path still costs about 90–190 ns more than plain bzz. That cost comes from the RNG draw, the counter read, and a dirty cache line when an increment fires. Next steps: a branch-free fast path, counters in a separate side array, and SIMD node search.
- **Restructuring is very rare:** 0.07–0.38% of lookups change a key's level.

### 5.6 Tiering under a DRAM budget (Phase 4, I/O-model simulation)

`engine/bench/sim_tier.c`: n = 2²⁰ records × 128 B (128 MB), 4 KB pages, 4M lookups. The learner trains on the first third, and the last third is measured. Budget M = 1–20% of the data size, and everything in DRAM is charged against it: hot records, routing nodes, fence keys, the page cache and the frequency sketch. Read I/O counts page misses. Write I/O counts record migrations plus **dirty-page write-backs caused by counter updates**. Results are in `results/sim_tier_<workload>.csv`.

**This is a model, not a system.** "2-Tree" here is our approximation of it: a hot record store with CLOCK eviction and sampled promotion over B+-tree pages with LRU. Its hot share α and promotion probability p are tuned per budget *in its favour*. It is not the authors' code. The paper needs the real systems (LeanStore and 2-Tree) on real hardware.

Read I/O per lookup (lower is better). rt_hot_learned = rank = tier with the hot class, learned online. rt_hot_oracle = the same with true frequencies.

| workload | scheme | 1% | 2% | 5% | 10% | 20% |
|---|---|---:|---:|---:|---:|---:|
| zipf 0.8 | B+-tree + LRU | 0.950 | 0.911 | 0.844 | 0.766 | 0.644 |
| | 2-Tree (tuned) | 0.725 | 0.699 | 0.604 | 0.518 | 0.445 |
| | **rt_hot_learned** | **0.716** | **0.647** | **0.559** | **0.505** | **0.405** |
| | rt_hot_oracle | 0.702 | 0.629 | 0.520 | 0.423 | 0.315 |
| zipf 0.99 | B+-tree + LRU | 0.737 | 0.657 | 0.559 | 0.475 | 0.374 |
| | 2-Tree (tuned) | 0.410 | 0.366 | 0.295 | 0.253 | 0.224 |
| | **rt_hot_learned** | **0.399** | **0.329** | **0.284** | **0.225** | **0.206** |
| | rt_hot_oracle | 0.393 | 0.317 | 0.248 | 0.184 | 0.124 |
| zipf 1.2 | B+-tree + LRU | 0.360 | 0.280 | 0.205 | 0.159 | 0.113 |
| | 2-Tree (tuned) | 0.121 | 0.098 | 0.082 | 0.076 | 0.066 |
| | **rt_hot_learned** | **0.119** | **0.096** | **0.073** | **0.061** | **0.053** |
| hotspot (8 shifts) | B+-tree + LRU | 0.979 | 0.945 | 0.843 | 0.681 | 0.388 |
| | 2-Tree (tuned) | **0.443** | **0.272** | **0.240** | 0.185 | 0.122 |
| | rt_hot_learned | 0.923 | 0.876 | 0.587 | **0.117** | **0.098** |
| uniform | B+-tree + LRU | 0.994 | 0.984 | 0.954 | 0.904 | **0.804** |
| | 2-Tree (tuned) | 0.993 | 0.985 | 0.957 | 0.910 | 0.820 |
| | rt_hot_learned | 0.995 | 0.986 | 0.961 | 0.930 | 0.864 |

Write I/O per lookup, learned hot class vs 2-Tree: zipf 0.99 is 0.001 / 0.005 / 0.058 / 0.057 / 0.085 vs 0.008 / 0.073 / 0.059 / 0.051 / 0.023. Writes are lower at small budgets and higher at 20%. On uniform at 20% the learned hot class writes 0.42 per lookup, because it churns noise across the boundary.

**What the simulation says**
- **On stationary skew, rank = tier with a learned hot class beats the tuned 2-Tree approximation at every budget** (zipf 0.8 / 0.99 / 1.2). The margin is 1–20% fewer page reads, and it does this with one index instead of two. The oracle row shows another 2–46% available from better frequency estimation.
- **It loses badly on shifting hotspots at small budgets** (1–5%): 0.92 vs 0.44 at 1%. The decay half-life is fixed at n, so after a shift the new hot keys take a long time to accumulate counts. Recency-driven CLOCK adapts within one pass. At 10–20% it wins (0.117 vs 0.185). This is the **fixed half-life problem** again (see §5.2), now with an I/O cost attached. **Phase 5 (online half-life selection) is required, and §5.7 implements it.** In a 2¹⁶-key smoke run, half-life n/4 with sweeps every n/8 beats 2-Tree on hotspot from 5% up (0.134 vs 0.152). It still loses at 1–2% (0.244 vs 0.162 at 2%), roughly doubles write I/O, and hurts stationary skew.
- **On uniform it is slightly worse at large budgets**, and churns writes. A hot class cannot help when nothing is hot, and noise crosses the boundary. It needs a minimum-evidence rule before admission.

**Three design lessons, each found by measurement**
1. **Probabilistic membership loses.** The first version used tier = {level ≥ T}, where level = (geometric + bias)/b. That makes DRAM membership *proportional sampling* rather than top-k: a cold key has a 2⁻ᵀᵇ chance to be in DRAM, and every routing record costs DRAM. It lost to 2-Tree at every budget (rows rt_learned / rt_oracle / rt_plain in the CSVs). The fix is the **hot class**: rank = (hot bit, geo + bias). This is still a pure rank function, so the hot set is still an ancestor-closed top subtree, but its membership is now deterministic top-k by estimated frequency.
2. **Rank the hot class on the counter, not on the depth bias.** The depth bias is a *relative* weight clamped at 0. Every below-average key ties at 0, so large budgets could never fill. Ranking on the decayed Morris counter (an absolute log-frequency) fixed this. Before the fix, 2¹⁶ zipf 0.99 at 20% read 0.33; after it, 0.23.
3. **Counters must not live in cold records.** An in-record counter on a cold key dirties its page on every increment, costing 0.3–0.6 write I/O per lookup without sampling (see `rt_learned` above: 0.34 on zipf 0.99). Sampling 1/8 cuts writes but costs 5–15% in read I/O, because the estimates become noisy. The fix is a **decayed count-min sketch of Morris counters in DRAM for cold keys**, TinyLFU-style. Its size is 4 × 2·capacity bytes, about 8 B per hot slot, charged to the budget. Hot keys keep their in-record counters, which live in DRAM anyway. With the sketch, lookups never write cold records.

### 5.7 Online half-life selection (the learning component)

**Mechanism.** The candidate half-lives are n/16, n/4, n and 4n. Each one is an expert, scored by **miniature simulation** (Waldspurger et al., USENIX ATC 2017):
- A hash-sampled ~1/1024 of the keys forms the sample.
- On that sample, the exact capacity-bounded hot-class policy is replayed once per expert, with capacity scaled by the sample rate.
- Every expert is scored on every sampled access, so this is the full-information setting.
- Weights follow **Hedge with fixed share** (η = 4, share = 0.02, one update per 256 sampled accesses).
- The tree adopts the leader's half-life, with a 5% switching margin.

The sample table (about 26 KB at 2²⁰ keys) is charged to the DRAM budget.

*Design note:* the first version gave each expert its own frequency sketch and scored it by "is this key above your threshold?". That scoring was biased. Short-memory experts' thresholds bottomed out at 1, so their implied hot sets exceeded the capacity between refits, and they always looked best. Miniature simulation enforces the same capacity on every expert, so the comparison is fair.

**Results** (2²⁰ keys, 4M lookups, same model as 5.6; `results/sim_tier_ada1024_<workload>.csv`). Read I/O per lookup:

| workload | scheme | 1% | 2% | 5% | 10% | 20% |
|---|---|---:|---:|---:|---:|---:|
| hotspot | 2-Tree (tuned) | **0.443** | **0.272** | 0.240 | 0.185 | 0.122 |
| | fixed half-life (5.6) | 0.923 | 0.876 | 0.587 | 0.117 | 0.098 |
| | **adaptive** | 0.722 | 0.306 | 0.243 | 0.167 | 0.101 |
| zipf 0.99 | 2-Tree (tuned) | 0.410 | 0.366 | 0.295 | 0.253 | 0.224 |
| | fixed | 0.399 | 0.329 | 0.284 | 0.225 | 0.206 |
| | **adaptive** | 0.401 | 0.330 | **0.269** | 0.227 | **0.194** |
| zipf 0.8 | 2-Tree / fixed / **adaptive** at 10% | | | | 0.518 / 0.505 / **0.485** | |
| zipf 1.2 | 2-Tree / fixed / **adaptive** at 2% | | 0.098 / 0.096 / **0.092** | | | |
| uniform | 2-Tree / fixed / adaptive at 20% | | | | | **0.820** / 0.864 / 0.862 |

Leaders chosen: on hotspot, n/16 at 1–2% budgets and n/4 at 5–10%; on zipf 0.99, 4n. That matches intuition, and nothing was tuned per workload.

**What it changed**
- **The hotspot loss mostly closed.** At 2% budget the gap went from 0.876 vs 0.272 to 0.306 vs 0.272. At 5% it is a tie (0.243 vs 0.240), and at 10–20% it wins. It **still loses at 1%** (0.722 vs 0.443). At that size the hot set holds fewer keys than the hotspot has, so recency (CLOCK) beats any frequency estimate.
- **Stationary skew kept its wins**, and on several budgets read I/O and write I/O both improved. For example, zipf 0.99 at 5%: read 0.284 → 0.269, write 0.058 → 0.022.
- **It cost one point:** hotspot at 10% (0.117 fixed vs 0.167 adaptive). Here the fixed half-life n happened to be better than the n/4 that the sampled simulation preferred. That is the price of a noisy, sampled choice, and it is still better than 2-Tree.
- **Uniform is unchanged.** With nothing to learn, the remaining loss at 10–20% is boundary churn. It needs an admission rule, not a half-life.
- A 4096-key sample did not beat a 1024-key sample: it costs 4× the memory, for similar choices.

---

## 6. The real engine: szz on an SSD (built and measured)

Everything in §5.1–5.7 ran in memory or in an I/O-model simulation. This section is the real system: disk pages, a buffer manager, a redo log, checkpoints, crash recovery, and wall-clock time on an NVMe SSD, against baselines that run on **the identical storage stack**.

### 6.1 What was built

| Component | File | What it does |
|---|---|---|
| Node store | `engine/src/nstore.c` | Variable-size nodes stored as extents of 4 KB blocks, read and written with **unbuffered direct I/O** (`FILE_FLAG_NO_BUFFERING` / `O_DIRECT`), so the OS page cache never helps. A mapping table (node id → extent, 34 B per node, charged to the DRAM budget) and a byte-budgeted **GCLOCK** cache. Hot nodes are pinned. **Shadow-paged checkpoints** with two alternating superblocks and CRCs. |
| Redo log | `engine/src/wal.c` | Logical `put`/`delete` records with CRCs and group commit (`sync_every`). A torn tail is detected and truncated on replay. |
| **szz** | `engine/src/szz.c` | The blocked zip-zip tree as a storage engine. Rank = (hot bit, geo); geo comes from a seeded key hash, so the **shape is never logged** (Lemma 1 of the theory note). Nodes of hot level are pinned in DRAM (Lemma 2). Admission follows TinyLFU: a doorkeeper Bloom filter, then a decayed count-min sketch of Morris counters, a reset window of 10× the hot capacity, and admission against the weakest of 8 sampled hot keys with a hysteresis of half a doubling. It also has range scans, the hot tier sized from the DRAM left after fixed overheads, and an optional hill-climbed hot/cold split. |
| Disk B+-tree | `engine/src/dbt.c` | 4 KB nodes, leaf chaining, the same node store, log and checkpoints. Inner pages get a higher GCLOCK weight, the same rule szz gets. |
| 2-Tree | `engine/src/dbt.c` | Re-implementation of Zhou et al. (CIDR 2023): a DRAM record store (CLOCK, sampled promotion with p = 0.1) over a cold disk B+-tree. Records **move** between the two, and scans are a streaming merge. |
| RocksDB adapter | `engine/bench/rdb_adapter.c` | RocksDB 11.14 through its C API: direct I/O for reads, flush and compaction; block cache + memtables sized to the same budget; index and filter blocks charged to the cache. Linux/WSL only. |
| Benchmark | `engine/bench/bench_real.c` | YCSB A–F generated to the YCSB spec (scrambled Zipfian θ = 0.99, "latest" for D, scans of 1–100 for E), plus a moving hotspot, uniform, and **trace replay**. Every run starts from a byte-identical copy of the loaded database. It reports throughput, p50/p99/p99.9 latency, data-structure reads and writes per op (and bytes), and peak DRAM against the budget. |
| Traces | `engine/tools/trace_conv.c` | Converts Twitter twemcache (OSDI '20) and Meta CacheLib kvcache CSVs into a compact binary trace. |
| Tests | `engine/tests/test_{nstore,szz,dbt,crash}.c` | Differential tests against a reference map under tiny budgets with constant migration; crash recovery from checkpoint + log and from the log alone; and a **process-kill test**. All pass on Windows and Linux. |

**Crash consistency (process kill).** A child process inserts keys with every put committed and checkpoints every 5000 puts, while reads drive tier migration. The parent kills it with `TerminateProcess` at a random moment, reopens the database, and checks it with one ordered scan. Six rounds were killed at 13k–312k acknowledged puts. Every round had **0 lost or wrong acknowledged keys, 0 keys beyond the acknowledged prefix, and intact structural invariants**.

### 6.2 Measured: the matrix (2²⁰ records × 120 B, DRAM 2/5/20% of data)

Setup: Windows 11, NTFS, NVMe SSD, direct I/O, one thread, 300k warm-up + 300k measured operations, log group commit every 64 updates. Every engine's measured DRAM stayed **within its budget** (mapping table, sketch and indexes included). Raw data: `engine/results/real_matrix.csv`.

Results at 2% DRAM, from the **first** matrix (before the fixes in §6.3):

| Workload | szz reads/op | B+-tree | 2-Tree | szz KB read/op | B+-tree | 2-Tree |
|---|---|---|---|---|---|---|
| YCSB-A/B/C (scrambled Zipf) | **0.67** | 1.11 | 0.84–0.90 | 8.5 | 4.4 | 3.4–3.6 |
| YCSB-D (latest) | 1.05 | **0.61** | 0.69 | 16.9 | 2.4 | 2.8 |
| YCSB-E (scans) | **1.50** | 3.14 | 3.47 | 47.8 | 12.6 | 13.9 |
| Moving hotspot (1% contiguous range) | 1.39 | **0.72** | 0.86 | 17.1 | 2.9 | 3.4 |
| Uniform | 1.93 | **1.46** | 1.87 | 26.9 | 5.8 | 7.5 |

At 5% and 20% the B+-tree and 2-Tree match or beat szz on everything except scans, and szz's throughput trails, because its reads are larger.

### 6.3 What the real system exposed, and what was fixed

1. **Admission churn (fixed).** The cold sketch was 2× the hot capacity wide. With a million cold keys it saturated, every estimate looked hot, and szz migrated **0.14–0.45 records per operation**, even on read-only YCSB-C. Each migration rewrites cold nodes (Theorem 5), so szz wrote 0.12–0.64 pages per op on read-only workloads. The fix is TinyLFU's design (Einziger et al., TOS 2017): a doorkeeper Bloom filter, a reset window of 10× capacity, and admission hysteresis. YCSB-C writes fell from **0.123 to 0.043 per op** at 5%, and reads stayed the same.
2. **Big nodes defeat CLOCK (partly fixed).** A cold node holds a geometric run of records (Lemma 4: mean ≈ B, size-biased ≈ 2B). With b = 7, a miss reads **7–24 KB**, so a 5.8 MB cache holds only ~300 nodes. The clock hand then laps in ~100 ops, and inner nodes used every ~65 ops get evicted. The fix is GCLOCK (Nicola et al., 1992) with weight 7 for inner levels, which took uniform from 1.65 to 1.15–1.55 reads/op. The B+-tree's inner pages are only 0.35% of its data, so it never had this problem.
3. **Inner levels hold whole records (structural, not fixed).** A B+-tree's routing levels hold keys and pointers (≈ 0.44 B of DRAM per record). szz's inner levels hold real records with their values (≈ 1.16 B per record at b = 7, about **2.6×**). A narrower leaf band (`leaf_band`) makes leaves smaller (−35–50% bytes per read). But it moves more records into level 1 and raises level-1 misses, so it does not pay off.
4. **The DRAM split is not the bottleneck.** A hill-climbing hot/cold split changed nothing measurable: the hot tier rarely filled its capacity.

Results at 5% DRAM after fixes 1–2 (`results/fix2.csv`):

| Workload | szz reads/op | B+-tree | szz kops/s | B+-tree |
|---|---|---|---|---|
| YCSB-C | **0.53** | 0.59 | 12.1 | 13.1 |
| YCSB-B | **0.53** | 0.59 | 9.6 | 12.4 |
| Moving hotspot | 0.87 | **0.11** | 8.0 | **84.4** |
| Uniform | 1.55 | **0.98** | 3.2 | **9.3** |

### 6.4 What the real system says about the thesis

- **Confirmed:** with **scattered** skew and a **small** DRAM budget, a record-granular hot tier that is also the top of the index needs fewer I/Os than a page cache: 40% fewer reads than a B+-tree at 2%. Range scans read **half** as many nodes as the B+-tree and 2-Tree. Recovery needs only logical redo, and a process kill loses no acknowledged write.
- **Refuted, or not shown:** szz does **not** beat a B+-tree with a good buffer pool in general.
  - When hotness clusters in key space (moving hotspot, YCSB-D "latest"), a page cache gets it for free. The B+-tree was 8× better on the hotspot at 5%.
  - On uniform access, szz's bigger nodes and record-carrying inner levels cost about 1.6× the reads.
  - Bytes per read are 2–4× a B+-tree's, so szz's throughput trails even where it reads fewer times.
- **Consequence for a paper.** The defensible claim is narrower than "a new kind of database". It is: *a single ordered index whose rank is its storage tier, with logical-only recovery, beats a page-granular buffer pool on scattered skew at small memory budgets, and loses on spatially clustered or uniform access, for the structural reasons in §6.3.* Making it general requires two things that are not built: B+-style **key-only inner levels** (with values only in leaves or the hot tier) and **size-capped nodes**.

### 6.5 Not done yet

| Item | Status |
|---|---|
| RocksDB comparison | Adapter built and smoke-tested in WSL. The full run (all engines on one Linux file system) is pending. |
| LeanStore | Source downloaded. It needs system packages (`apt-get`, needs the user's password). Not built. |
| MSR Cambridge traces | Need acceptance of the SNIA license by the user. Not downloaded. |
| Concurrency | Not built. Design: readers never restructure (migrations queue to one writer); thread-safe node store with per-thread pin lists and latch-free hits. |
| Space amplification | Shadow paging grows the working file during a run (szz 174 → 403 MB, B+-tree 200 → 323 MB). Not yet reclaimed by compaction. |
| Selector in the real engine | The online half-life selector (§5.7) exists only in the simulator. The real engine uses TinyLFU's fixed window instead. |

## 7. Prior art and how szz differs

| Work | What it does | Difference from szz |
|---|---|---|
| Chen, Cao, Stepin, Chen, *On the Power of Learning-Augmented Search Trees*, ICML 2025 | Treaps with composite priority −⌊log log(1/w)⌋ + U(0,1); a B-tree version that cuts the treap into same-tier subtrees and blocks each with B-treaps; static optimality O(log_B(1/w)). Experiments count comparisons at n = 1000. | Their "tier" is a priority group, **not a storage tier**: no DRAM/disk placement, no buffer manager, no durability, no system. szz's rank is binary (hot/cold) under a hard DRAM capacity, learned online with bounded memory (sketch), and the residency boundary is a tree level. The rank formula and the blocking idea are theirs or earlier, and **must not be claimed**. |
| Lin, Luo, Woodruff, ICML 2022 | Learned treaps from predicted frequencies. | Same as above: a data-structure result. |
| Zhou et al., *Two is Better Than One: The Case for 2-Tree*, CIDR 2023 | DRAM hot tree + disk cold tree; records migrate between them. | The closest system. szz uses **one** ordered tree: scans need no merge, there is one place per record, and the residency boundary is a level. 2-Tree beats szz on clustered and uniform access in our measurements. |
| SINLK (Zhao et al., arXiv 2025) | DRAM + CXL placement of index nodes; ancestor-closed fast-memory set; promotion moves a hot leaf's path. | Places **nodes** by level. szz places **records** by rank, so the ancestor closure is a consequence of heap order, not a maintained invariant. |
| Golovin, B-skip-lists / B-treaps (2009–10); Safavi & Seybold, randomized block search trees (2023) | Blocking randomized trees by rank band. | szz's blocking is this idea applied to zip-zip ranks. **Not novel.** |
| LeanStore (Leis et al., ICDE 2018), Umbra (Neumann & Freitag, CIDR 2020) | Pointer swizzling; variable-size pages. | szz's node store borrows variable-size extents. LeanStore itself is not yet compared. |
| TinyLFU (Einziger et al., TOS 2017), GCLOCK (Nicola et al., 1992), miniature simulation (Waldspurger et al., ATC 2017) | Admission, replacement, and cache-model components. | Used as components, cited, **not claimed**. |
| Hekaton/Siberia (Levandoski et al., ICDE 2013) | Offline hot/cold classification of records from access logs. | szz classifies online, inside the index. |

---

## 8. Evaluation a Q1 reviewer will require

| Dimension | Required |
|---|---|
| Baselines | In-memory and on-disk B+-tree (LMDB and the SQLite B-tree are C), RocksDB (LSM, C API), **2-Tree** (re-implemented), **learned treap / learned B-tree of Chen et al.** (the direct competitor), splay, ART. Also LeanStore if it can be built. |
| Workloads | YCSB A–F at Zipf θ 0.5–1.2; real traces: Twitter cache traces (OSDI '20), Meta CacheLib, MSR Cambridge block traces; a TPC-C key-access trace; and **shifting-hotspot traces with published parameters**. |
| Metrics | Throughput and p50/p99 latency **under a sweep of DRAM budgets** (0.5–20% of data); I/Os per op; memory utilization (hot bytes per DRAM byte); adaptation time after a shift; thread scaling 1–64; recovery time; space overhead per record. |
| Ablations | zip vs zip-zip vs treap ranks; bias on/off; fixed vs learned half-life; τ; slack; sampled vs exact counters. |
| Theory | (i) Expected depth O(log(W/w)) under noisy, decaying weights, in the style of Chen et al.; (ii) amortized migration bound per record; (iii) expected hot-tier size; (iv) Hedge regret for half-life selection. |
| Rigor | ≥ 5 seeds with confidence intervals; hyper-parameters tuned on held-out traces; released artifact (ACM badges). |

**Venues.** Realistic Q1 journals: **VLDB Journal, ACM TODS, IEEE TKDE, ACM TOS, Information Systems**. The usual route is a strong conference/workshop version first (DaMoN, CIDR, or VLDB/SIGMOD with luck), then the extended journal paper. Realistic timeline: **6–12 months** of focused work.

---

## 9. Roadmap (ordered; each step has a go/no-go)

| Phase | Work | Go / no-go |
|---|---|---|
| **0. Novelty search (1–2 wk)** | Search for "heap-ordered tiering", treap/zip-tree hot-cold placement, and history-independent recovery in DB storage. Read Chen et al. ICML 2025 in full, especially its dynamic and B-tree sections. | If "rank = tier" is already published, pivot the contribution to the concurrency/recovery properties, or stop. |
| **1. Core hardening (2–3 wk)** | Learned mode without per-lookup writes (sampled counters); Hedge over half-lives; range scans; cheaper decay than `exp2`. | Learned beats or matches zip-zip on uniform, and beats splay on multi-threaded skewed reads. **Partly done:** integer Morris counters with epoch decay and sampling (writes on 3–12% of lookups, not 100%). Hedge over half-lives and range scans are not done. |
| **2. Blocking (3–4 wk)** | Cache-line micro-nodes for the hot stratum. | Single-thread wall clock within 1.5× of a B+-tree on skewed reads. **Plain bzz passes (1.25–1.34× on zipf); learned fails (1.53–1.60×)** (§5.5). |
| **3. Tiered storage (4–6 wk)** | Cold-fringe pages, swizzling, buffer budget τ, WAL. | Beats a B+-tree with an LRU buffer pool on I/Os per op under a tight DRAM budget, and is competitive with 2-Tree. **In simulation: passes on stationary skew, fails on shifting hotspots at 1–5% budgets** (§5.6). Real pages, swizzling and WAL are not built. |
| **4. Concurrency (3–4 wk)** | OLC; scaling to 16+ threads. | Near-linear read scaling; beats a splay tree and a latch-coupled B+-tree. |
| **5. Full evaluation + theory (4–6 wk)** | §7 in full. **Online half-life selection is done in simulation** (§5.7): miniature simulation + Hedge with fixed share. Still open: a regret statement for the sampled, switching selector; an admission rule for no-skew workloads; and the 1% hotspot case. | Matches 2-Tree on hotspot at 1–5% without losing the stationary wins. **Met at 5%, not at 1–2%.** |
| **6. Write-up and artifact (3–4 wk)** | Paper, artifact, and MiniDB demo on top of SZZ. | |

### Immediate fixes to the existing repo (independent of the paper)

1. Rename `ZipZipTreeCache` and its policy names to zip tree. Alternatively, move the Python demo onto the C engine through `ctypes`. Otherwise the demo misstates what it runs.
2. Fix the clock and page-id masks in `_pack_utility` (B2).
3. Rename "RL" to "online expert selection (Hedge)" in the UI, docs and conclusion text.
4. Add Belady/OPT, S3-FIFO and SIEVE to the cache benchmark, so the existing results can be compared honestly.
