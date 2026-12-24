# Comparing Blueprint A and option (b): a do-it-yourself guide

- **A:** a concurrent, self-tuning biased zip-zip **index** that lives in memory.
- **(b):** a canonical, diffable **storage engine** on disk. "Canonical" means the tree's shape depends only on the keys and a seed. Two copies holding the same data therefore have byte-identical pages, so they can be compared, synced, verified and recovered cheaply.

Work through the four parts in order:
1. Read the prior work and answer its questions.
2. Run the kill experiments.
3. Fill in the scorecard.
4. Decide.

Paths are relative to `engine/` unless noted.

---

## 1. What the repo already shows (check these first)

### In-memory lookup cost

Source: `results/bench_lookup_v3.txt`. Setup: n = 2^20 keys, 3 seeds, steady state. Figures are ns per lookup.

| Workload | btree | sorted array | zipzip | learned zip-zip (`learned_log`) | blocked zip-zip (`bzz_learned`) | splay |
|---|---|---|---|---|---|---|
| uniform | **285** | 362 | 1342 | 1624 | 530 | 1482 |
| Zipf 0.99 | **352** | 374 | 1031 | 860 | 562 | 890 |
| Zipf 1.2 | **192** | 262 | 615 | 493 | 294 | 295 |
| hotspot | **346** | 400 | 1323 | 1224 | 643 | 588 |

A plain in-memory B-tree beats every zip-zip variant on every workload. On skewed data the margin is 2.4–3.8× against the binary zip-zip versions and 1.5–1.9× against the blocked one.

The learned version does visit fewer nodes on skew: 19.4 vs 25.9 per lookup on Zipf 0.99. But a binary tree takes a cache miss at every node, and that costs more than the visits saved.

### Read scaling on Zipf 0.99

Source: `results/bench_concurrent_rep1.csv`. Figures are millions of operations per second.

| Structure | 1 thread | 8 threads |
|---|---|---|
| zipzip (no locks) | 0.77 | 6.4 |
| splay tree with one mutex | 1.79 | 0.87 |
| sorted array | 3.85 | 23.3 |

Zip-zip scales cleanly, but the only thing it beats is a straw man: a splay tree behind a single global lock.

### Disk engine, reads per operation

Source: `results/factor_analysis.md`. Figures are reads per op, lower is better; "best B+ tree" means pinned or unpinned, whichever did better.

| DRAM budget | szxp | Best B+ tree | 2-Tree | szxp vs best B+ tree |
|---|---|---|---|---|
| 2% | 0.457 | 1.000 | 0.868 | −54% |
| 5% | 0.358 | 0.586 | 0.417 | −38% |
| 20% | 0.285 | 0.393 | 0.341 | −28% |

szxp also writes 40–50% less.

These are single runs on Windows with a shared disk. The improvement is consistent across workloads, but no confidence intervals have been computed yet.

### What this means

A's core claim, "biasing makes lookups faster", already loses to a B-tree in our own measurements. (b)'s core claim, "canonical shape costs nothing on disk", is supported so far. What (b) still has to show is the cost of hashing and how it differs from prior work.

---

## 2. Reading list and the question to answer for each

Read the abstract, the contributions list and the evaluation section of each. Write one line per paper: *what they claim / what is left for us.*

### Prior work for A

| Paper | Question to answer |
|---|---|
| Tarjan, Levy, Timmel, *Zip Trees*, WADS 2019 / ACM TALG 2021 | Does it already describe a concurrent zip tree? If yes, "first concurrent zip tree" is dead. |
| Gila, Goodrich, Tarjan, *Zip-zip Trees: Making Zip Trees More Balanced, Biased, Compact, or Persistent*, WADS 2023 | Is concurrency listed as open? What exactly do biased zip-zip trees guarantee? |
| Afek, Kaplan, Korenfeld, Morrison, Tarjan, *CBTree: A Practical Concurrent Self-Adjusting Search Tree*, DISC 2012 | Its throughput on skewed workloads. This is the baseline A must beat. |
| Aksenov, Alistarh, Drozdova, Mohtashami, *The Splay-List: A Distribution-Adaptive Concurrent Skip-List*, DISC 2020 | Same question. It is the newest concurrent self-adjusting structure. |
| Bagchi, Buchsbaum, Goodrich, *Biased Skip Lists*, Algorithmica 2005 | How close it is to a biased zip-zip tree. |
| Lin, Luo, Woodruff, *Learning-Augmented Binary Search Trees*, ICML 2022 | Do they handle frequencies that change over time? This is where the "regret-adaptive" angle has to differ. |
| Herbster, Warmuth, *Tracking the Best Expert*, Machine Learning 1998 | The exact Fixed-Share bound, and what it assumes about the learner. |
| Leis, Kemper, Neumann, *The Adaptive Radix Tree*, ICDE 2013 | ns/lookup on skewed data. This is the reviewer's "why not ART?" |
| Mao, Kohler, Morris, *Cache Craftiness for Fast Multicore Key-Value Storage* (Masstree), EuroSys 2012 | Multicore read throughput. This is the reviewer's "why not Masstree?" |

### Prior work for (b)

| Paper or system | Question to answer |
|---|---|
| Wang et al., *ForkBase: An Efficient Storage Engine for Blockchain and Forkable Applications*, PVLDB 2018. It defines SIRI, Structurally-Invariant Reusable Indexes. | **The most important one.** Is szx's inner tree a SIRI? Which ForkBase gaps remain: disk I/O under a small DRAM budget, a buffer cache, recovery? |
| Auvolat, Taïani, *Merkle Search Trees: Efficient State-Based CRDTs in Open Networks*, SRDS 2019 | Merkle Search Trees use hash-derived levels, which is the same mechanism as our hash ranks. How do we differ beyond being disk-backed and cache-aware? |
| Dolt "prolly trees": the docs at docs.dolthub.com and the DoltHub blog posts on prolly trees | Their reported cost versus a B-tree, in reads and writes. Is there a published gap we can close? |
| Golovin, *B-Treap: A Uniquely Represented Alternative to B-Trees*, ICALP 2009 | Uniquely represented B-trees already exist in theory. What do we add? (A real engine, caching and recovery.) |
| Naor, Teague, *Anti-Persistence: History Independent Data Structures*, STOC 2001 | The formal definitions. Which of weak or strong history independence does szx satisfy? |
| Hao, Chandramouli, *Bf-Tree*, PVLDB 2024 | Our record tier copies its mini-page idea. Credit it explicitly. |
| Zhou, Leis et al., *Two is Better Than One: The Case for 2-Tree for Skewed Data Sets*, CIDR 2023 | Already a baseline. Check the workloads match theirs. |
| QMDB (2025) and LETUS (SIGMOD 2024, industry track) | Recent authenticated storage engines. Verify their details first, then ask: are they canonical, and how fast are they? |

**Kill rules:**
- If ForkBase/SIRI already shows canonical B-tree pages with competitive I/O under limited DRAM, (b)'s novelty shrinks to the caching design.
- If the zip-tree papers already present a concurrent zip tree, A loses "first concurrent".

---

## 3. Experiments: one decisive test per option

### A: can a zip-zip index beat a B-tree in memory?

The repo already contains a B-tree that wins (section 1). To keep A alive you would need all three of these:
1. **A1. Blocked learned zip-zip vs btree, single thread.** Run `./build/bench_lookup.exe 20 2000000 3 out.csv`. On Zipf 1.2, `bzz_learned` must reach at least parity with `btree`; today it is 294 vs 192 ns.
2. **A2. Against ART.** Get a C implementation of ART (for example the libart project on GitHub) and add it to `bench_lookup.c`. On Zipf 0.99, zip-zip must be within about 20% of ART.
3. **A3. Scaling against a fair concurrent baseline.** Extend `bench_concurrent.c` with a reader-writer-locked or optimistic B-tree. Run with 1/2/4/8/12 threads and 5–10% writes (`./build/bench_concurrent.exe 20 8000000 12 out.csv` covers reads only today).

If A1 or A2 fails, A only works as a **theory** paper: noisy counters plus a tracking-regret bound, with node visits as the measure. That points to a different venue, such as ESA, SPAA or ALENEX, not TKDE as a systems paper.

### (b): what does canonical, verifiable storage cost?

1. **B1. Hashing cost on writes.** Add a 32-byte hash to every node, recomputed when the node is written; use xxh3 for a quick estimate, BLAKE3 for the real version. Rerun YCSB-A and YCSB-F at 2% and 20% DRAM, three runs each:
   `./build/bench_real2.exe run szxp 20 120 data/L20_szx5b 2 ycsb-a 300000 300000 out.csv 0.5`
   - **Pass:** p99 latency and throughput within 10% of unhashed szxp.
   - **Rough expectation:** szxp reads about 10.6 KB per read. BLAKE3 runs at about 1–3 GB/s on one core, so hashing should take about 4–10 µs per node write, compared with about 20–100 µs for the SSD write itself.
2. **B2. Shape depends only on keys and seed.** Load the same key set in two different orders, each with a different hot workload, checkpoint both and compare the page files. Do the same after deleting and re-inserting keys.
   - **Pass:** byte-identical pages, or identical root hashes once hashing exists.
   - **If it fails,** find which structure depends on history. The record tier only holds clean copies, so it should not leak into on-disk pages, but nobody has tested this yet.
3. **B3. Diff and sync cost.** Change k random keys in a 1M-key database, for k from 1 to 10^5. Measure the nodes read to find the differences by walking both trees and skipping subtrees with equal hashes.
   - **Pass:** O(k · log n) nodes, against a full scan for a B+ tree without hashes.
   - Compare against a prolly-tree implementation: Dolt, or a small one you write yourself.
4. **B4. Keep the I/O gain.** Rerun `bench/run_factor.sh` with hashing on. **Pass:** the szxp lead over the best B+ tree holds within a few percentage points.

---

## 4. Scorecard

Give each row a score from 0 to 5 and multiply by the weight. Fill it in after sections 2 and 3, not before.

| Criterion | Weight | A | (b) | Evidence |
|---|---|---|---|---|
| Survives the closest prior work (CBTree and Splay-List for A; ForkBase/SIRI and Merkle Search Trees for b) | 3 | | | Section 2 notes |
| Wins its decisive experiment (A1–A2 for A; B1 and B4 for b) | 3 | | | Section 3 |
| Fits the goal "a new kind of db, not an index" | 2 | | | — |
| Has a one-sentence insight a reviewer will repeat | 2 | | | — |
| Can be finished on available hardware (12 cores, Windows; Linux and NVMe needed for the final numbers) | 1 | | | — |
| Time to submission (5 = under 2 months, 1 = over 6) | 1 | | | — |
| Has theory that can actually be proved | 1 | | | — |

Pick whichever totals higher.

If both score low on the first row, the honest fallback is option (a) from earlier: an analysis paper on why the zip-zip disk engine converged to a Bf-Tree, aimed at a workshop.

---

## 5. Checklist

- [ ] Read ForkBase/SIRI and Merkle Search Trees; write the "what's left for us" lines.
- [ ] Read the zip tree, zip-zip tree, CBTree and Splay-List papers; record whether concurrency is open.
- [ ] Run A1 (it already exists) and decide whether A2 is worth adding.
- [ ] Run B2; it needs no new code beyond a page-file comparison.
- [ ] Implement node hashing and run B1.
- [ ] Fill in the scorecard.
