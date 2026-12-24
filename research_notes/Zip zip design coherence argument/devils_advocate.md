# Devil's advocate: is "one index whose rank decides storage tier" a forcing principle, or a bundle of separable, already-published properties?

Scope: an adversarial but fair check of the nine claimed properties of the szz design (`engine/src/szz.c`, `docs/szz_theory.md`, `docs/q1_critical_analysis.md`) against Bf-Tree, 2-Tree / Tiered-Indexing, LeanStore / vmcache, SINLK, Spitfire, prolly trees / Merkle Search Trees, and logical-recovery work. Labels used below: **[verified]** means read in the primary text during this pass; **[project]** means read from the project's own docs or CSVs; **[inferred]** means my reasoning, not a source claim.

Project sources used (local files):
- `C:/Users/aacer/Documents/self-adjusting-db/docs/q1_critical_analysis.md` (sections 3, 5.6, 6.1–6.4, 7)
- `C:/Users/aacer/Documents/self-adjusting-db/docs/szz_theory.md` (Lemmas 1, 2, 4; Theorems 3, 5)
- `C:/Users/aacer/Documents/self-adjusting-db/docs/prior_art_szx.md`
- `C:/Users/aacer/Documents/self-adjusting-db/engine/results/real_matrix.csv`, `fix2.csv`, `szx_matrix.txt`

---

## Q1. Property by property: who already provides it, at what cost, and is rank = tier necessary or only sufficient?

### Takeaway
Each of the nine properties is already provided, alone or in pairs, by a published system. Rank = tier is a *sufficient* way to get several of them at once, but it is *necessary* for none. The one combination that no system I checked offers is this: **(1) record-granular hot tier + (3) exclusive placement (one copy per record) + (5) single-structure scans + (7) a content-canonical shape, together in one buffer-managed engine.** That combination is the only defensible novelty claim, and it carries a structural cost: exclusive placement forces cold-node rewrites on every migration (Theorem 5).

### Cited Findings

**Summary matrix** (details follow below)

| # | Property | Already provided by | Cost there | Rank = tier necessary? |
|---|---|---|---|---|
| 1 | Record-granular hot tier inside the index | Bf-Tree mini-pages (in-index, per leaf); 2-Tree / Tiered-Indexing (separate tree) | Bf-Tree: per-leaf variable buffer and a mapping table; 2-Tree: second index | No: Bf-Tree does it inside one B-tree |
| 2 | Ancestor-closed DRAM top | LeanStore (by construction), SINLK (explicit guarantee), Bf-Tree (pins all inner nodes) | LeanStore: unswizzle children first; SINLK: path promotion and ordered demotion | No: falls out of any "parents before children" eviction rule |
| 3 | No separate hot index / no migration table | Bf-Tree (single tree; mini-page shares the leaf's page ID) | A mapping table, which szz also has (34 B per node) | No |
| 4 | Cold lookups O(log_B gap) because hot keys are separators | Nothing identical. A B+-tree with pinned inner nodes already gets about 1 I/O per cold lookup for about 0.35–0.5% of data in DRAM | See Q4 | Unique mechanism, but no I/O advantage over pinned inner nodes; it only saves DRAM accounting |
| 5 | Scans without merging two structures | Any plain B+-tree; Bf-Tree merges *locally* per leaf and grows hot mini-pages to full pages | Bf-Tree: local merge; 2-Tree: global merge | No. Also, the measured scan win comes from node size, not from avoiding a merge (Q5) |
| 6 | Logical-only recovery, no SMO logging | The project's own B+-tree baseline (shadow paging + logical redo); Lomet et al. logical recovery | Needs an operation-consistent (well-formed) index at redo start | No (project's own prior-art note concedes this) |
| 7 | Canonical layout (replica identity, structural diff) | Prolly trees (Dolt), Merkle Search Trees (atproto), B-treaps / history-independent B-trees | Content addressing, hashing | No. Also, szz's hot bit makes the shape depend on per-replica access history (Q6) |
| 8 | Bounded migration under drift | TinyLFU-style admission (which szz itself uses), 2-Tree sampling, Bf-Tree 1% promotion, Spitfire probabilistic migration | Knob tuning | No. szz migrated *more* than 2-Tree on uniform in the project's own runs |
| 9 | Reads never restructure | Every B+-tree; Bf-Tree OLC on inner nodes | — | No. Only a contrast with splay trees. Cache admission on read is a write in every design, szz included |

**Property 1: record-granular hot tier inside the index**
- [verified] Bf-Tree caches individual records in a per-leaf, variable-length "mini-page". Each leaf has at most one mini-page, and mini-pages are "for leaf pages only (i.e., not for inner nodes)". On a read miss, Bf-Tree loads the leaf from disk and, "with a small probability (defaulting to 1%)", inserts the record into the mini-page — [Bf-Tree, PVLDB 17 (2024)](https://vldb.org/pvldb/vol17/p3442-hao.pdf)
- [verified] Mini-pages are reached by the normal descent: "the last level inner node stores a page ID, which references a mini-page or a leaf page," via a mapping table — [Bf-Tree](https://vldb.org/pvldb/vol17/p3442-hao.pdf)
- [verified] Bf-Tree positions itself against earlier record-caching systems ("Two-Tree, Siberia, Anti-caching, and Tree-line") and argues that "record-level caching cannot operate alone, as it does not benefit range scans" — [Bf-Tree](https://vldb.org/pvldb/vol17/p3442-hao.pdf)
- [verified] 2-Tree keeps hot records in a separate DRAM tree and cold records in a buffer-managed on-disk tree, migrating "at the record-level" — [2-Tree, CIDR 2023](https://www.cidrdb.org/cidr2023/papers/p57-zhou.pdf)
- [project] The project's own prior-art check already concluded that its Bf-Tree-like successor design (szx) is "essentially Bf-Tree's mini-page" and "cannot be claimed as new" — `docs/prior_art_szx.md`
- [inferred] What differs in szz is that hot records are *removed* from the cold structure (exclusive placement). Bf-Tree's cached records are clean copies (record types "Cache: Dirty False, Existence True"), and 2-Tree "focus[es] on an inclusive migration policy", which "avoids modifying the bottom tree during migration" — [Bf-Tree](https://vldb.org/pvldb/vol17/p3442-hao.pdf); [2-Tree](https://www.cidrdb.org/cidr2023/papers/p57-zhou.pdf). Both competitors therefore chose inclusivity *to avoid* the write cost szz pays.

**Property 2: ancestor-closed DRAM top**
- [verified] LeanStore: "we never unswizzle (and therefore never evict) a page that has swizzled children. A B-tree inner node, for example, can only be unswizzled (and eventually evicted) if all of its child nodes have been unswizzled." The authors note this "implicitly prioritizes inner pages over leaf pages during replacement." So LeanStore's resident set is ancestor-closed by construction — [LeanStore, ICDE 2018](https://db.in.tum.de/~leis/papers/leanstore.pdf)
- [verified] SINLK (CXL tiering for B+-trees and radix trees) guarantees that "all ancestors of a fast memory node should be placed in fast memory" (a "single-boundary structure"). Promotion moves a hot leaf's whole path, and demotion queues a parent only after its children leave — [SINLK, arXiv 2507.18559](https://arxiv.org/html/2507.18559)
- [verified] Bf-Tree "by default pins the inner nodes in memory", which is trivially ancestor-closed. Pinning is optional, and users can "only pin the first few levels" — [Bf-Tree](https://vldb.org/pvldb/vol17/p3442-hao.pdf)
- [inferred] In szz, ancestor closure is free from heap order (Lemma 2). That is elegant, but other systems get the same invariant from a one-line eviction rule. The claim must be "free", not "unique". SINLK places *nodes*, and szz places *records*; that distinction is property 1, not property 2.

**Property 3: no separate hot index / no migration table**
- [verified] Bf-Tree is one tree. A mini-page "and its leaf page share the same page ID, locking the mini-page will also" lock the leaf. No second index exists — [Bf-Tree](https://vldb.org/pvldb/vol17/p3442-hao.pdf)
- [project] szz still has a node-id → extent mapping table (34 B per node, charged to DRAM) — `docs/q1_critical_analysis.md` §6.1. So "no table" means no *hot-key* table, which Bf-Tree also avoids.

**Property 5: scans without merging**
- [verified] Bf-Tree range scans scan "the mini-page and leaf page and then merg[e]", and to mitigate the cost a frequently scanned mini-page grows "to the full page size", so "the buffer pool can also behave as a page-level cache" — [Bf-Tree](https://vldb.org/pvldb/vol17/p3442-hao.pdf)
- [verified] 2-Tree: "The scan of a 2-Tree structure merges the scans of the individual trees." In its own scan experiment, 2B+tree "performs similarly compare[d] to a single B+tree" because the top tree is mostly cached and most scan I/O comes from the bottom tree — [2-Tree](https://www.cidrdb.org/cidr2023/papers/p57-zhou.pdf)
- [inferred] So the merge in 2-Tree costs CPU, not I/O, in its authors' measurements. "No merge" is a CPU and simplicity win, not an I/O win.

**Property 6: logical-only recovery**
- [verified] Bf-Tree uses "a simple ARIES-style physiological logging mechanism". Its log entry "points to a page on disk and describes an operation", and recovery loads a snapshot and replays the WAL. Note that "Logging/snapshotting/checkpointing ... are disabled for all baselines" in Bf-Tree's evaluation — [Bf-Tree](https://vldb.org/pvldb/vol17/p3442-hao.pdf)
- [verified] 2-Tree observes that "migration does not change logical user content". It wraps migrations in system transactions that "do not need to force log records", and uses ARIES for the disk-resident variant — [2-Tree](https://www.cidrdb.org/cidr2023/papers/p57-zhou.pdf)
- [verified, via search snippet of the paper] Logical redo recovery requires that any index used for data placement be well-formed before redo begins. Any tree whose checkpoint is operation-consistent meets this — [Lomet, Tzoumas, Zwilling, "Implementing Performance Competitive Logical Recovery", PVLDB 2011 (arXiv 1105.4253)](https://arxiv.org/pdf/1105.4253.pdf)
- [verified, search snippet] Lomet & Tuttle frame logical logging as recording "the name of the operation and the parameters" — [Redo Recovery after System Crashes, VLDB 1995](https://www.vldb.org/conf/1995/P457.PDF)
- [project] The project's own B+-tree baseline (`dbt`) uses the same shadow-paged checkpoints plus logical redo, and the project concedes that "the canonical shape is not what enables it" — `docs/prior_art_szx.md`

**Property 8: bounded migration**
- [verified] 2-Tree's "Probabilistically Deferred Upward Migration" samples which accessed records move up, giving "a tunable level of thrash resistance" — [2-Tree](https://www.cidrdb.org/cidr2023/papers/p57-zhou.pdf)
- [verified] Bf-Tree's promotion rate defaults to 1%, and its evaluation sweeps it from 1% to 100% — [Bf-Tree](https://vldb.org/pvldb/vol17/p3442-hao.pdf)
- [verified, search snippets only; full text not read] Spitfire uses a probabilistic, four-decision migration policy (DRAM/NVM admission and eviction), tuned automatically. It argues that "the choice of the data migration policy is significantly more important" than auxiliary optimizations such as mini-pages — [Spitfire, SIGMOD 2021](https://www.pdl.cmu.edu/PDL-FTP/NVM/spitfire.pdf)
- [project] szz migrations (300k measured ops): uniform 67,819 / 120,506 / 133,424 at 2 / 5 / 20%, against 2-Tree's 110,414 / 96,072 / 55,465. Hotspot: 49,726 / 78,294 / 83,918 against 89,396 / 71,456 / 43,862 — `engine/results/real_matrix.csv`. **szz did not migrate less than 2-Tree at 5–20%.** The "O(log f) promotions per record" bound comes from the in-memory bias design (§3). The real engine uses TinyLFU admission, which is borrowed, not derived from rank.

**Property 9: reads never restructure**
- [verified] Bf-Tree "implements optimistic latch-coupling on inner nodes". Inner nodes "are rarely modified" — [Bf-Tree](https://vldb.org/pvldb/vol17/p3442-hao.pdf)
- [project] The project's concurrency claim (12× over splay at 8 threads) is against a *splay tree under a global mutex*, in memory, and the real engine has no concurrency yet ("Not built") — `docs/q1_critical_analysis.md` §5.3, §6.5
- [inferred] In every tiering design (szz, 2-Tree, Bf-Tree), a read can trigger admission, which is a write. szz queues these to a writer; Bf-Tree inserts into a mini-page with 1% probability. "Reads never restructure" holds for any B+-tree. It distinguishes szz only from self-adjusting trees.

### Inferences
- The principle "rank decides tier" *implies* 1, 2, 3 and 5 at once, which is a genuine economy of mechanism. It does not make them *better* than other mechanisms, and properties 6, 8 and 9 do not depend on it at all.
- Exclusive placement is the hidden assumption behind properties 3, 4 and 5. It is also the reason for the measured write cost (Q5). Both main competitors deliberately chose inclusive placement.

### Gaps
- Tiered-Indexing (VLDB J 34:45, 2025) full text could not be retrieved: Springer redirects to an auth page, and MIT DSpace returned HTTP 429. Only abstract-level facts via search are available: it generalizes 2-Tree to hash tables, heap files and LSM-trees, with "I/O-efficient record migration" and an optimistic-lock-coupling consistency mechanism — [MIT DSpace record](https://dspace.mit.edu/handle/1721.1/162344); [Springer DOI](https://link.springer.com/10.1007/s00778-025-00928-6). Its migration cost, scan and recovery details remain unverified here.
- Spitfire was checked only through search snippets.
- vmcache (SIGMOD 2023) was not checked in depth. It is a page-granular buffer manager (virtual-memory-assisted translation, exmap) and offers nothing at record granularity, so it is relevant only as the "strong page-cache baseline".

---

## Q2. Bf-Tree specifically: which of properties 1–9 does it provide?

### Takeaway
Bf-Tree provides 1, 2 (by pinning), 3, 8 (crudely, with 1% promotion) and 9. It provides 5 partially (local per-leaf merge, plus full-page mini-pages for scan-hot leaves) and 6 in a physiological rather than logical form. It does **not** provide 4 (cold lookups use ordinary pinned inner nodes) or 7 (no canonical shape). Bf-Tree is therefore the baseline that szz must beat, and it is open source.

### Cited Findings
- (1) Record caching inside a per-leaf mini-page; (3) one tree, shared page ID — [Bf-Tree](https://vldb.org/pvldb/vol17/p3442-hao.pdf)
- (2) Inner nodes pinned by default, with direct pointers. The paper's justification: inner nodes "usually take less than 1% of the total B-Tree size" and are "much more frequently accessed than leaf pages" — [Bf-Tree](https://vldb.org/pvldb/vol17/p3442-hao.pdf)
- (5) Local merge per leaf; scan-hot mini-pages grow into full mirrors; mini-pages also cache "range gaps" and "phantom" (negative) records — [Bf-Tree](https://vldb.org/pvldb/vol17/p3442-hao.pdf)
- (6) Snapshot (inner pages written to disk with a special mapping table) plus WAL replay. Its eviction merges the dirty mini-page into the leaf "while retaining the hot records in the mini-page" — [Bf-Tree](https://vldb.org/pvldb/vol17/p3442-hao.pdf)
- (9) Optimistic latch coupling on inner nodes — [Bf-Tree](https://vldb.org/pvldb/vol17/p3442-hao.pdf)
- Headline claims: "2.5× faster than RocksDB (LSM-Tree) for scan operations, 6× faster than a B-Tree for write operations, and 2× faster than both B-Trees and LSM-Trees for point" lookups. Setup: 200M records of 32 B, Zipf 0.9, 2 GB cache, best of five runs, logging disabled for all systems — [Bf-Tree](https://vldb.org/pvldb/vol17/p3442-hao.pdf)
- Bf-Tree compares against 2-Tree-style record caching and LeanStore. In memory, it reports similar performance to LeanStore and a 23.9× scale factor against LeanStore's 14.5× — [Bf-Tree](https://vldb.org/pvldb/vol17/p3442-hao.pdf)

### Inferences
- [inferred] Bf-Tree's measurements use 32-byte records and logging switched off. szz uses 120-byte values with group-commit logging on. A fair head-to-head needs Bf-Tree with its WAL enabled, at the project's record size and DRAM budgets.
- [inferred] Bf-Tree's admission (1% random) is cruder than szz's TinyLFU. A reviewer will say that admission is orthogonal and could be ported into Bf-Tree. Any szz win attributable to admission policy must be ablated by giving Bf-Tree the same admission rule.

### Gaps
- Bf-Tree's DRAM accounting for mini-page overhead per cached record was not extracted (each KV has 8 B of metadata; mini-pages start at 64 B). It is unclear how Bf-Tree behaves at 2% budgets with 120 B values.

---

## Q3. 2-Tree, Tiered-Indexing, LeanStore / vmcache, Spitfire, SINLK: what do they already capture?

### Takeaway
2-Tree gets record-granular residency with a second index, inclusive migration and ARIES. It also reports that its scan merge costs little I/O. LeanStore already gives an ancestor-closed resident set and near-in-memory speed at page granularity. SINLK already gives ancestor-closed, path-promoted, node-granular tiering with an explicit single fast/slow boundary per path. Spitfire shows that migration *policy* dominates structural tricks.

### Cited Findings
- 2-Tree: hot and cold records live in separate trees. Downward eviction uses a CLOCK-like scan over reference bits. Upward migration is sampled. The policy is inclusive. Migrations are system transactions without forced log writes, and recovery uses ARIES — [2-Tree](https://www.cidrdb.org/cidr2023/papers/p57-zhou.pdf)
- 2-Tree argues *against* a record cache inside a page-based engine: "one needs to devise a new recovery mechanism that both handles the record cache and page-based storage manager". 2-Tree instead "can operate through page-oriented access only" and reuses ARIES — [2-Tree](https://www.cidrdb.org/cidr2023/papers/p57-zhou.pdf)
- 2-Tree reports record caching's weakness for scans: an LSM-tree with a row cache had "83% lower throughput" on scan mixes, so "caching at the block-level is more versatile than caching at the record-level" — [2-Tree](https://www.cidrdb.org/cidr2023/papers/p57-zhou.pdf)
- LeanStore: pointer swizzling, a cooling stage for speculative unswizzling, and a parent-after-children eviction order — [LeanStore](https://db.in.tum.de/~leis/papers/leanstore.pdf)
- SINLK: leaf-centric frequency counters, a log histogram for thresholds, a periodic cooler that halves counts, separate promotion and demotion executors, and watermarks. It reports up to 71% higher throughput and 81% lower P99 than MEMTIS and HM-optimized indexes — [SINLK](https://arxiv.org/html/2507.18559)
- Spitfire: three-tier DRAM/NVM/SSD buffer manager with probabilistic migration, tuned automatically — [Spitfire](https://www.pdl.cmu.edu/PDL-FTP/NVM/spitfire.pdf) (snippets only)

### Inferences
- [inferred] SINLK is the closest *structural* precedent for "the fast tier is a top subtree with one boundary per path". It differs from szz in placing nodes rather than records, and in maintaining the invariant explicitly instead of getting it from heap order.
- [inferred] 2-Tree's own argument suggests that szz's exclusive, record-in-index design is exactly what makes ARIES-style reuse hard. szz sidesteps this with shadow paging and logical redo, which any tree can also use.

### Gaps
- No vmcache-specific evidence was gathered on a page-level cache's behavior under scattered skew at 2% budgets. The project's own B+-tree (GCLOCK) is the only page-cache data point available.

---

## Q4. Is property (4) real? Do hot keys acting as separators actually reduce cold-lookup I/O?

### Takeaway
The O(log_B |gap|) bound is real as a statement about szz's shape, but it does **not** reduce I/O compared with a B+-tree that keeps its inner levels in DRAM. That B+-tree already does one I/O per cold lookup at about 0.35–0.5% of data size. Property 4 is a DRAM-*accounting* effect: the same bytes serve as cache and router. It pays off only when the hot set is at least n/B records, and per routed leaf it costs roughly 10× more DRAM than key-only separators.

### Cited Findings
- [project] Theorem 3 and its corollary: the cold search depth depends on the gap size. "Once C ≳ n/B, a typical gap holds fewer than B keys", and a cold lookup costs about one I/O — `docs/szz_theory.md` §3
- [project] A B+-tree's routing levels cost ≈ 0.44 B of DRAM per record. szz's inner levels hold whole records (≈ 1.16 B per record at b = 7, about 2.6×). B+-tree inner pages are 0.35% of its data — `docs/q1_critical_analysis.md` §6.3
- [project] Pinned DRAM per hot record ≈ 162 B at 120 B values — `docs/szz_theory.md` §7
- [verified] Bf-Tree: inner nodes "usually take less than 1% of the total B-Tree size", which is why it pins them all — [Bf-Tree](https://vldb.org/pvldb/vol17/p3442-hao.pdf)
- [project] The project's B+-tree baseline does **not** pin inner nodes; it only weights them in GCLOCK. It shows more than 1 read per op on uniform: 1.46 at 2% and 0.98 at 5% (`real_matrix.csv`). A B+-tree with pinned inner nodes would be expected to read at most about 1 page per uniform lookup [inferred].

### Inferences (quantitative, [inferred] from the project's own constants)
Setup: n = 2^20, records ≈ 128 B, data ≈ 128 MB, 2% budget ≈ 2.68 MB (`real_matrix.csv`).
- **B+-tree with pinned inner nodes.** About 0.44 B per record × 2^20 ≈ 0.46 MB. Every cold lookup is 1 leaf I/O of 4 KB. The remaining ≈ 2.2 MB is a page cache.
- **szz routing cold lookups to 1 I/O through hot keys alone** needs C ≳ n/B hot records:
  - b = 7 (B = 128): 8,192 hot records × 162 B ≈ 1.33 MB, about 2.9× the B+-tree's routing DRAM. In return, each cold "leaf" node averages about 128 records, ≈ 16 KB, and the size-biased landing node is ≈ 2B, consistent with the measured 7–24 KB per miss.
  - At equal I/O size (b = 5, B = 32, about 4 KB nodes): 32,768 hot records × 162 B ≈ 5.3 MB, about 4% of data. That exceeds the whole 2% budget.
  - Per routed region, a B+-tree separator costs about 16 B (key + pointer) and szz costs about 162 B (a whole record), so roughly 10×.
- **Conclusion.** Hot-key separators cannot beat pinned key-only inner levels on cold-lookup I/O. They can only avoid *double-paying* for keys that are both hot and routing. The most DRAM this can save is the B+-tree's inner-node footprint, ≤ 0.35–0.5% of data. If the hot set is smaller than n/B, or clustered (one large gap), szz must keep cold inner levels, and in szz those carry full records. That is the 2.6× penalty in §6.3.
- The measured 2% win (szz 0.67 reads/op vs B+-tree 1.11 on YCSB-C) therefore comes mostly from *record-granular caching of scattered hot keys* (property 1) plus a baseline that lets inner pages fall out of DRAM. It does not come from the separator effect. Bf-Tree combines property 1 with pinned inner nodes, so it should capture most of this gain. That is a prediction to test, not a measured fact.
- **Attribution test.** Run szz against (a) a B+-tree with inner nodes pinned and (b) Bf-Tree, at 0.5 / 1 / 2 / 5% budgets. If szz's cold-miss reads per op are not lower than (a)'s at equal bytes per read, property 4 has no I/O value.

### Gaps
- No experiment in the repo isolates property 4: cold-lookup I/O at fixed hot-set size, with versus without hot keys acting as separators.
- The DRAM per cached record in Bf-Tree was not extracted, so the per-hot-record comparison (162 B against Bf-Tree's overhead) is not quantified.

---

## Q5. The project's own measurements: where did szz lose, and are those losses inherent to rank = tier?

### Takeaway
szz wins on read *count* at small budgets with scattered skew and on short scans. It loses on bytes per read, throughput, clustered hotness, "latest" access (YCSB-D), uniform access, and write I/O during migration. Two of the causes can be fixed without abandoning canonical rank = tier: record-carrying cold inner levels, and large variable nodes. The other two are close to inherent to *exclusive record-granular placement*: clustered hotness and migration write cost. Mitigating them pushes the design toward inclusive or page-granular caching, which is Bf-Tree.

### Cited Findings ([project] throughout)
- 2% budget, reads per op (KB read per op), from `real_matrix.csv` and `docs/q1_critical_analysis.md` §6.2:
  - YCSB-C: szz 0.669 (8.7 KB), B+-tree 1.111 (4.6 KB), 2-Tree 0.904 (3.7 KB). Throughput: szz 6,466 ops/s, B+-tree 5,807, 2-Tree 7,097.
  - YCSB-D: szz 1.048 (17.3 KB), B+-tree 0.610 (2.5 KB), 2-Tree 0.693. Throughput: szz 5,433 ops/s, B+-tree 13,343.
  - YCSB-E: szz 1.50 (48.9 KB), B+-tree 3.14 (12.9 KB), 2-Tree 3.47 (14.2 KB).
  - Hotspot: szz 1.39, B+-tree 0.72, 2-Tree 0.86. Uniform: szz 1.93, B+-tree 1.46, 2-Tree 1.87.
- 5% budget after the fixes (`fix2.csv`):
  - YCSB-C: szz 0.532 reads/op (6.8 KB), 12.1 kops/s; B+-tree 0.586 (2.4 KB), 13.1 kops/s.
  - Hotspot: szz 0.996 reads/op, 0.234 writes/op, 5.7 kops/s; B+-tree 0.105 reads/op, 0.0125 writes/op, 84.4 kops/s.
  - Uniform: szz 1.548 reads/op (28.5 KB); B+-tree 0.979 (4.0 KB).
- 20% budget (`real_matrix.csv`):
  - Uniform: szz writes 0.64 per op with 133k migrations, against 0.05 for the B+-tree.
  - Hotspot: szz 0.228 reads/op against 0.093 for the B+-tree.
- The szx Bf-Tree-like variant at 2% YCSB-C: 0.738 reads/op (6.0 KB) against B+-tree 1.026 and 2-Tree 0.868 (`szx_matrix.txt`). Rank = tier szz had about 9% fewer reads (0.669) but about 44% more bytes per op. Note a large run-to-run variance in B+-tree throughput between the two matrices: 5,807 against 1,946 ops/s on YCSB-C at 2%.
- The project's diagnoses (`docs/q1_critical_analysis.md` §6.3, §6.4):
  - Admission churn: fixed with a TinyLFU doorkeeper and a reset window.
  - Big nodes defeat CLOCK: partly fixed with GCLOCK.
  - Inner levels hold whole records: structural, not fixed.
  - The hot/cold DRAM split is not the bottleneck.

### Inferences (inherent vs fixable)
- **Record-carrying cold inner levels: fixable while keeping canonicity** [inferred]. Make the cold part B+-style, with key-only separators and values only in leaves, as prolly trees already do while staying history-independent (see Q6). The hot top can keep whole records. This keeps rank = tier for hot keys and removes the 2.6× routing penalty.
- **Large, geometrically sized nodes (Lemma 4): fixable while keeping canonicity** [inferred]. Dolt chooses chunk boundaries from a hash *and* the current chunk size through a CDF, so chunks cluster around 4 KB and the tree stays history-independent ([Dolt prolly tree docs](https://www.dolthub.com/docs/architecture/storage-engine/prolly-tree)). szz could cap node size with a deterministic, content-defined rule instead of pure rank bands. The cost: Theorem 3's clean level-count argument and the "level = ⌊g/b⌋" story no longer hold exactly.
- **Clustered hotness (hotspot, YCSB-D): largely inherent to exclusive record-granular admission.**
  - A page cache brings in a whole hot range with one I/O.
  - szz admits one record at a time and splits cold nodes on each promotion (Theorem 5). It recorded 0.23 writes per op on read-mostly hotspot at 5%, against 0.0125 for the B+-tree.
  - Range or page admission (Bf-Tree's grow-to-full-page; dual buffering) is the known fix. But in szz, promoting a whole range to hot still rewrites the cold tree, because records must *leave* it.
  - Only inclusive caching avoids that write, and inclusive caching gives up "one place per record" (properties 3 and 5 as stated).
- **Uniform: mostly fixable** (node size and inner levels above), plus an admission rule. With no skew, no tiering scheme helps. szz should degrade to "B+-tree with pinned inner levels" and currently does not.
- **Bytes per read and throughput: follow from node size,** so fixable as above. Until then, "fewer reads" is not "faster": szz throughput trails on YCSB-B and YCSB-C at 5% even with fewer reads.
- **The YCSB-E scan "win" is mostly a node-size effect, not a no-merge effect.** szz read half as many nodes but 3.4–3.8× the bytes (48.9 KB against 12.9 KB). A B+-tree with 16 KB leaves, or with prefetching (LeanStore implements scan prefetch), would likely close the read-count gap. 2-Tree's own data says its merge costs little I/O ([2-Tree](https://www.cidrdb.org/cidr2023/papers/p57-zhou.pdf)).

### Gaps
- No szz run with key-only cold inner levels or size-capped nodes exists, so "fixable" is a design argument, not a measurement.
- Only 2 runs per configuration and one machine; the B+-tree throughput variance noted above suggests the confidence intervals are wide.
- No Bf-Tree or LeanStore numbers on the project's stack (`docs/q1_critical_analysis.md` §6.5).

---

## Q6. Canonical shape: does anything already give replica identity and diffing, and does canonicity help recovery?

### Takeaway
Content-defined, hash-ranked trees with deterministic shape and efficient structural diff already exist in production: prolly trees in Dolt, and Merkle Search Trees in Bluesky's atproto. szz's *cold* structure (hash-derived geometric level, banded by b bits) is essentially a Merkle Search Tree with fanout 2^b, minus the hashes. Worse for the claim, szz's hot bit makes the shape a function of (keys, **hot set**). The hot set is per-replica access history, so two replicas with identical data but different workloads have *different* shapes. For recovery, canonicity adds nothing that shadow paging plus logical redo does not already give any tree.

### Cited Findings
- Prolly trees: "No matter which order you insert, update, or delete values, the Prolly tree is the same." Blocks sharing a content address are stored once, and the diff algorithm "scales with the size of the differences, not the size of the tree." Boundaries come from a hash of key and chunk size, and only keys are hashed, so value updates do not shift boundaries — [Dolt docs](https://www.dolthub.com/docs/architecture/storage-engine/prolly-tree)
- Merkle Search Tree in atproto: a key's layer is "the number of leading binary zeros in the hash ... divide[d] by two", giving fanout 4. "The overall structure and shape of the MST is deterministic based on the current key/value content ... regardless of the history of insertions and deletions" — [atproto repository spec](https://atproto.com/specs/repository)
- [project] Lemma 1: T(K) is a function of (K, H). Node ids and disk addresses "still depend on history" — `docs/szz_theory.md` §2. So byte-identical replica images are *not* delivered as built.
- [project] Earlier history-independent structures: Golovin's B-treaps and B-skip-lists, and Bender et al. (PODS 2016) history-independent external-memory structures — `docs/prior_art_szx.md`, citing [Bender et al. PODS 2016](https://www3.cs.stonybrook.edu/~bender/newpub/2016-BenderBeJo-PODS-history-independent.pdf)
- Logical redo needs only a well-formed index at redo start — [Lomet, Tzoumas, Zwilling (arXiv 1105.4253)](https://arxiv.org/pdf/1105.4253.pdf). The project's own B+-tree baseline achieves logical-only recovery through shadow-paged checkpoints — `docs/prior_art_szx.md`

### Inferences
- [inferred] Replica identity and diff in szz would require either (a) synchronizing H across replicas, which defeats per-node hot tiers, or (b) diffing only the hot-independent skeleton. Option (b) is just an MST or prolly tree over keys. Either way, the "rank = tier" part is *in tension with* canonical layout, not a source of it.
- [inferred] What canonicity can still buy for recovery:
  1. After a crash, the hot set can be discarded or restored without logging (consequence 2 of Lemma 1). But in 2-Tree and Bf-Tree, cached records are clean, inclusive copies, so losing them is equally harmless.
  2. The tree could in principle be rebuilt from a sorted key dump with no structural checkpoint. But any B+-tree can bulk-load deterministically from sorted input.
  3. One unique possibility: verifying a recovered tree against a recomputed canonical form, i.e., self-checking recovery. Nobody in the project has implemented or claimed this.
- [inferred] A non-canonical B+-tree with deterministic split rules is canonical only under bulk load. Incremental inserts make its shape order-dependent. Truly history-independent B-trees therefore need randomization or hashing, as in Golovin and Bender et al. So "canonical shape" is a genuine difference from LeanStore and Bf-Tree, but not from MST or prolly trees.

### Gaps
- The original Merkle Search Tree paper (Auvolat & Taïani, SRDS 2019) was not fetched. It is cited here only through the atproto spec, which describes the construction.
- No source was found that combines a history-independent tree with a buffer-managed, crash-safe, tiered engine. This may be the open niche suggested in `docs/prior_art_szx.md`, but the absence was not confirmed by a targeted search.

---

## Q7. Strongest reviewer objections, and the experiment or proof that would answer each

### Takeaway
A skeptical PC member will say that szz is Bf-Tree with exclusive placement and a Merkle-Search-Tree skeleton, and that every measured win comes from record-granular caching (Bf-Tree's idea) against a weakened B+-tree. The answers that would survive are concrete head-to-heads and ablations, listed below. None has been run yet.

### Cited Findings
These objections are built from evidence cited above: [Bf-Tree](https://vldb.org/pvldb/vol17/p3442-hao.pdf), [2-Tree](https://www.cidrdb.org/cidr2023/papers/p57-zhou.pdf), [LeanStore](https://db.in.tum.de/~leis/papers/leanstore.pdf), [SINLK](https://arxiv.org/html/2507.18559), [Dolt](https://www.dolthub.com/docs/architecture/storage-engine/prolly-tree), [atproto](https://atproto.com/specs/repository), and the project files listed at the top.

### Inferences (objection → what answers it)

1. **"This is Bf-Tree."** Record caching inside one index, reached by normal descent, with pinned upper levels.
   - Answer: run a Bf-Tree (open-source Rust) head-to-head on the same SSD, record size (120 B), WAL on, and budgets of 0.5 / 1 / 2 / 5 / 20%. Report reads per op, bytes per op, writes per op, throughput, p99.
   - Ablation: give Bf-Tree szz's TinyLFU admission, so admission quality is not confounded with structure.
2. **"The B+-tree baseline is weak."** Its inner nodes are not pinned, so it shows 1.46 reads/op on uniform at 2%.
   - Answer: add a pinned-inner B+-tree and LeanStore. If szz's 2% scattered-skew win shrinks below about 10% against them, the headline claim must change.
3. **"Property 4 is accounting, not I/O."**
   - Answer, as a proof: state a theorem comparing cold-miss I/O of szz against a B+-tree with a DRAM budget M split between pinned inner nodes and a record cache. Show where, if anywhere, szz is strictly better. By the Q4 arithmetic this should be only when hot-set size ≥ n/B *and* M < inner footprint + hot set.
   - Answer, as an experiment: sweep M and the hot-set size on scattered Zipf, and plot cold-miss I/O against the C·B/n ratio.
4. **"Exclusive placement causes write amplification that competitors avoid by design."**
   - Answer: report writes per op and bytes written per migration against 2-Tree (inclusive) and Bf-Tree (clean copies), on read-only workloads.
   - Either show a variant with an inclusive hot tier that keeps the advantages, or prove a bound on amortized migration writes per op under a churn model. Theorem 5 is per-migration, not amortized against admissions.
5. **"Scan wins are node-size artifacts."**
   - Answer: compare at equal bytes per I/O, either B+-tree leaves of 16 KB or szz with size-capped 4 KB nodes. Report bytes read per scanned record and scan latency, not node counts.
6. **"Logical-only recovery is not unique."** The authors' own B+-tree baseline already has it.
   - Answer: drop it as a claim. Or show a recovery capability that needs canonicity, such as a verified rebuild or checkpoint-free restart from a key-ordered log. Measure recovery time against `dbt` and Bf-Tree's snapshot + WAL.
7. **"The canonical shape is an MST/prolly tree, and the hot bit breaks it across replicas."**
   - Answer, either of:
     - (a) restrict the replication and diff claim to the hot-independent skeleton and compare against Dolt or an MST implementation;
     - (b) demonstrate a use, such as structural diff of two szz instances with different hot sets, where diff cost scales with the data delta and not with the hot-set delta.
   - Otherwise remove property 7 from the paper.
8. **"Clustered hotness loses 8×, and real workloads are often clustered."** Examples: YCSB-D "latest", time-ordered keys.
   - Answer: a density-aware or range admission rule, and results on real traces (Twitter, CacheLib, MSR) reporting the share of skew that is scattered versus clustered.
   - Concede the regime boundary honestly, with a predictive metric (e.g., hot records per hot page) that says when to expect a win.
9. **"Concurrency claim is against a mutex-protected splay tree; real engine has none."**
   - Answer: implement OLC or latch-free reads in the real engine and scale to 16–64 threads against Bf-Tree (OLC) and LeanStore.
10. **"Bounded migration is TinyLFU's property, not rank's."** szz migrated more than 2-Tree on uniform at 5–20%.
    - Answer: ablate admission (TinyLFU vs sampled vs rank-derived bias). Prove a migration bound that depends on rank structure; otherwise credit TinyLFU.
11. **"Statistical rigor."** Two runs per point, large run-to-run variance in baseline throughput.
    - Answer: at least 5 seeds, confidence intervals, a pinned CPU frequency, and Linux with io_uring for parity with Bf-Tree.

### Gaps
- I found no published system providing exactly the combination (1) + (3, exclusive) + (5) + (7) in a buffer-managed engine. This is absence of evidence from a limited search (no targeted query for "history-independent tiered storage engine"), not a confirmed novelty.
- Whether a canonical tree with key-only cold inner levels and size-capped nodes keeps szz's 2% scattered-skew advantage is unknown until built.
