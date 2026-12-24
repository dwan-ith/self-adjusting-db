# Novelty Audit: Weight-Biased Zip-Zip Tree as a Single Clustered Index with "Rank = Tier" Placement

Scope: checks each claimed property of the proposed engine against the closest prior work. Status codes: (a) already published, (b) partially covered, (c) apparently open. Research cutoff is December 2026, with about 17 tool calls. Any claim not tied to a fetched source is marked as recalled from memory or listed as a gap.

## Q1. Has priority, level or rank been used to decide physical placement in a memory hierarchy?

### Takeaway
Yes, but only through **structural height or level**, not through a frequency-biased random rank. SINLK (2025) keeps an ancestor-closed, "single-boundary" top region of a B+tree or ART in DRAM and the rest in CXL memory. Hybrid host/near-memory skiplists put the upper skiplist levels in host memory. No source found uses a **learned, frequency-biased heap rank** with a threshold tau to choose the tier. That makes "rank = tier" **(b) partially covered**. The ancestor-closed boundary is published. Driving that boundary by a frequency-biased random rank in a single treap or zip tree is not.

### Cited Findings
- SINLK (Zhao, Dong, Wu, Chen, SJTU; arXiv July 2025) does node-grained placement of tree-index nodes on DRAM plus CXL memory. Its "layer principle" treats upper-level nodes as naturally hot. A new node goes to fast memory only if its level is above a threshold L_fast and its parent is already in fast memory. It maintains a "single-boundary structure", so every ancestor of a fast-memory node is also in fast memory. Promotion moves a hot leaf's whole slow-memory ancestor path up, and demotion goes bottom-up. Hotness comes from a log-scale histogram of leaf access counts that a "cooler" periodically halves. The authors report up to 71% higher YCSB throughput than MEMTIS. It is applied to Masstree (about 150 lines of code) and ART (about 50 lines). — [arXiv 2507.18559](https://arxiv.org/html/2507.18559v1)
  - A PVLDB vol. 19 paper by Zhao appeared in the same search ([p1499-zhao](https://www.vldb.org/pvldb/vol19/p1499-zhao.pdf)). It may be the published version, but this is **unverified**.
- Brown MICRO'19 SRC hybrid skiplist: "the frequently-traversed higher levels of the skiplist are maintained as a lock-free skiplist" in host memory, and the lower levels go in a near-data-processing skiplist. SPAA'22 (Choe et al.) extends the host-top/NMP-bottom split to B+trees. — [MICRO'19 SRC](https://cs.brown.edu/people/rbahar/papers/micro19_SRC-hybrid-skiplist.pdf); [SPAA'22](https://jiwon-choe.github.io/spaa2022-choe.pdf)
- ListDB (OSDI'22) notes that hybrid DRAM+NVMM indexes are a known approach. It also notes that a volatile DRAM index must be rebuilt from scratch after a failure. — [OSDI'22 Kim](https://www.usenix.net/system/files/osdi22-kim.pdf)
- 2-Tree (CIDR 2023) and Tiered-Indexing (VLDBJ 2025) give **separate** structures to hot and cold records. Neither uses heap order (see Q3). — [CIDR'23](https://www.vldb.org/cidrdb/papers/2023/p57-zhou.pdf)
- Chen et al. (ICML'25) use "tier" for priority groups τ_x = ⌊log₂ log_B(1/w_x)⌋. These are **not** memory-hierarchy tiers, and the paper has no DRAM, cache or disk placement. — [arXiv 2211.09251v3](https://arxiv.org/html/2211.09251v3)
- Learning-augmented skip lists (Fu et al., ICLR 2025, arXiv 2402.10457) put item i at level max(0, 1+⌊log(n·p_i)⌋) and then promote with probability 1/2 above that. This is almost exactly the proposed r1 = floor(log freq) + Geometric(1/2). They prove expected search time ≤ 2C + 2·min(log(1/p_i), log n) and robustness to arbitrarily wrong predictions. Placement is purely logical, with no memory hierarchy. — [arXiv 2402.10457](https://arxiv.org/abs/2402.10457v1); [ICLR'25 PDF](https://proceedings.iclr.cc/paper_files/paper/2025/file/f7e7fabd73b3df96c54a320862afcb78-Paper-Conference.pdf)
- RobustSL (Zeynali, Kamali, Hajiesmaili) is another frequency-predicted skip list with consistency and robustness guarantees. — [arXiv 2402.09687](https://arxiv.org/html/2402.09687v1)
- Golovin's B-skip-list and B-treap pack a randomized, uniquely represented structure into blocks of size B with depth O(log_B n). This is **block packing by rank**, but with uniform random priorities and no hot/cold tier. — [arXiv 1005.0662](https://arxiv.org/pdf/1005.0662); [B-treap ICALP'09](https://link.springer.com/chapter/10.1007/978-3-642-02927-1_41)

### Inferences
- The **rank formula itself is not novel**. Fu et al.'s skip-list level 1+⌊log(np_i)⌋ plus geometric promotion is the skip-list analogue. Gila et al.'s biased zip-zip trees and Chen et al.'s composite treap priority cover the tree versions. Do not claim the rank as a contribution.
- The **ancestor-closed DRAM top region is not novel** as a placement shape. SINLK states it explicitly ("single-boundary"), and it follows trivially for any top-k-levels policy.
- What looks open (c) is the **coupling**. Here the DRAM region is defined *intrinsically* by the index's own heap-ordered, frequency-biased rank (r1 ≥ τ), so no separate hotness tracker, path-promotion daemon or second index is needed. A record's tier changes only when its rank changes, which is a structural operation inside the one index. SINLK uses *level in a balanced B+tree* plus an external hotness histogram. Those are decoupled, which is why SINLK needs path migration and watermarks.
- Weak spot to address: in the proposed design, a node's rank sets its tier, but its **depth** also depends on other keys' ranks. So "DRAM bytes = number of nodes with r1 ≥ τ" is random and depends on the key distribution. SINLK sizes the fast region adaptively with watermarks. A reviewer will ask how τ is controlled under a fixed DRAM budget.

### Gaps
- I did not find any paper placing **treap or zip-tree nodes** in DRAM versus disk by priority. Absence in search is not proof of absence. Remaining queries to try: "biased treap external memory", "cache-aware treap", "B-treap hot".
- I did not fetch Bagchi, Buchsbaum and Goodrich "Biased skip lists" (Algorithmica 2005). From memory, it is a deterministic biased skip list for weighted keys with no memory-hierarchy placement, but this is **unverified here**.
- The Fu et al. ICLR version may contain a B-skip-list or external-memory variant. I only read the abstract-level summary.

## Q2. What exactly do Chen et al. (ICML 2025) propose for B-trees and dynamic predictions?

### Takeaway
It is theory plus a comparison-count simulation. The B-tree extension is a B-Treap à la Golovin with priority −⌊log₂ log_B(1/w)⌋ + U(0,1), and it is analysed in the external-memory model but **not implemented**. Dynamic weight changes cost O(|log(w′/w)|) rotations, or delete+insert for the B-tree version. There is no hot/cold memory placement, persistence or concurrency. Status: published for the learned-priority and dynamic-update theory. **No system** exists.

### Cited Findings
Source for every item in this section: [arXiv 2211.09251 v3](https://arxiv.org/html/2211.09251v3); [abs](https://arxiv.org/abs/2211.09251).
- Authors are Jingbang Chen, Xinyuan Cao, Alicia Stepin and Li Chen, with the arXiv comment "Accepted by ICML25". The versions are v1 (Nov 2022), v2 (Jul 2023) and v3 (May 2025).
- The binary composite priority is −⌊log log(1/w_x)⌋ + U(0,1). It uses a **double log** of 1/w, unlike the proposal's single log2(freq) plus a geometric term. Using relative frequency as w gives static optimality.
- B-tree:
  - A binary treap is partitioned into priority tiers, each part becomes a B-Treap, and the parts combine into one B-tree.
  - Expected depth is O((1/α)·log_B(1/w_x)) for B = Ω(ln^{1/(1−α)} n). The bounds hold w.h.p. for B = O(n^{1/2−δ}).
  - The analysis uses the external-memory model, and the B-tree version is **not implemented or evaluated**.
- Dynamic predictions:
  - Working-set score ω(i,x) = 1/(1+work(i,x))². The authors note it needs future knowledge and propose "causal proxies (e.g., past-only working-set size)".
  - A binary weight change costs O(|log₂(w′/w)|) expected rotations. A B-tree weight change is delete+insert, touching O((1/α)|log_B(w′/w)|) nodes.
  - Under inaccurate predictions the extra cost is O(Σ|log_B ω − log_B ω̃|).
- Experiments:
  - The metric is "total number of comparisons", not I/O or cache misses.
  - Workloads are synthetic: Zipfian, adversarial and uniform.
  - Baselines are learn-llw (Lin et al.), learn-skiplist (Fu et al.), RB, AVL, splay, B-tree of order 3, and a random treap.
  - Zip trees are not mentioned. Memory hierarchy, persistence and concurrency are not discussed.

### Inferences
- The proposal's claim of "bounded O(log f) migrations per record" is basically a corollary of Chen et al.'s O(|log(w′/w)|) update cost. The only new step is that rank changes only at power-of-two crossings. Status: **(b) partially covered**. The new part is interpreting a rank change as a *tier migration*, not the bound itself.
- The B-treap route (Golovin) is the published way to "pack the treap into blocks". The proposal's "pack each subtree below the boundary into a 4 KB page" must be differentiated from it, or shown to be simpler. Golovin himself called the B-treap "very complex to implement" ([arXiv 1005.0662](https://arxiv.org/pdf/1005.0662)).

### Gaps
- I read only the first ~100k of 139k characters of the HTML. The final appendix may contain additional experiments, though unlikely system ones.

## Q3. What do 2-Tree and Tiered-Indexing do, and what limitations do they admit?

### Takeaway
The design uses two (or N) separate physical structures with record-level migration. Upward migration is probabilistic sampling on bottom-tree reads. Downward migration is CLOCK-style eviction via a range scan of the top tree. Range scans merge both trees. The CIDR paper was single-threaded only, and the VLDBJ 2025 follow-up adds concurrency control and extends to hash tables, heap files and LSM-trees. This is the **primary systems baseline** for the proposal.

### Cited Findings
Source for the 2-Tree items below: [CIDR'23 PDF](https://www.vldb.org/cidrdb/papers/2023/p57-zhou.pdf).
- 2-Tree (Zhou, Yu, Graefe, Stonebraker, CIDR 2023):
  - Motivation: "an index block often has a small number of hot records and a larger number of cold ones".
  - Design: hot records go in a top tree and cold ones in a bottom tree, and the two can be tuned separately for memory and for storage. It generalizes to an N-Tree.
- Migration in 2-Tree:
  - Upward migration is "Probabilistically Deferred", with sampling rate D on reads that hit the bottom tree. This gives scan resistance.
  - Downward migration triggers when the memory budget is exceeded. A CLOCK-like reference bit is swept by a range scan from a clock hand, which avoids per-record LRU lists.
  - Both inclusive and exclusive copy policies are discussed.
  - A delete of a record that is not in the top tree inserts a tombstone placeholder into the top tree.
- Results:
  - Memory utilization is 15× better for B+trees and 20× better for LSM-trees on highly skewed workloads, with up to 1.7× throughput on a Zipfian IO-bound workload at equal memory.
  - The paper claims competitive range scans, evaluated with 100-record scans at Zipf 0.8.
  - Setup: LeanStore with 16 KB pages, RocksDB with 32 KB blocks, and 1 GB of memory, which is about 20% of the data.
- Admitted limitations: "This paper only covers the case where there is only one thread accessing a 2-Tree". Point lookups for cold keys search the top tree first, then the bottom one. Scans must merge two trees and de-duplicate.
- Tiered-Indexing (Zhou, Hao, Yu, Stonebraker, *VLDB Journal* 34, 45, 2025, DOI 10.1007/s00778-025-00928-6):
  - It generalizes 2-Tree to buffer-managed structures and extends hash tables, heap files and LSM-trees with I/O-efficient record migration.
  - It adds a concurrency-control scheme for concurrent migration.
  - Its motivation is "lukewarm" pages that stay pinned by a single hot record.
  - Graefe is **not** a co-author of the 2025 paper.
  - Sources: [MIT DSpace](https://dspace.mit.edu/handle/1721.1/162344); [Springer](https://link.springer.com/10.1007/s00778-025-00928-6)

### Inferences
- Against 2-Tree, the proposal's differentiators are as follows:
  - There is **one** index, so a cold miss needs no second lookup and range scans need no two-way merge.
  - Tier is a pure function of (key, rank), so no separate reference bits or clock sweep are needed.
  - Migration is deterministic given ranks, rather than sampled.
  - These are real but **incremental** design-level differences.
- Weak spots versus 2-Tree:
  - 2-Tree has buffer-managed B+tree fanout on both tiers, while a binary zip tree in DRAM has worse cache behaviour than a B+tree. Benchmarks must show the DRAM top is competitive.
  - Tiered-Indexing now handles concurrency, which the proposal will also need.
- Other hot-record migration systems to compare or cite:
  - HotRAP, for LSM-trees on tiered storage ([arXiv 2402.02070](https://arxiv.org/pdf/2402.02070)).
  - Splaying LSM-trees (Lively, Schroeder, Mendizábal, SIGMOD'18), which copies hot keys to the top LSM level ([listing](https://rmarcus.info/dbscholar/papers/h9098ac8f4695f15b)).
  - Siberia / Hekaton cold-data management ([MSR](https://www.microsoft.com/en-us/research/publication/trekking-through-siberia-managing-cold-data-in-a-memory-optimized-database/)).
  - Anti-Caching, which 2-Tree compares against.

### Gaps
- I could not fetch the Tiered-Indexing full text because Springer redirects to a login. Its concurrency-control mechanism and evaluation numbers are unverified.

## Q4. History independence and unique representation in databases, and their use for crash recovery or page dedup

### Takeaway
History-independent external-memory structures are well established: Golovin's B-treap (2009) and B-skip-list (2010), the Bender et al. HI cache-oblivious B-tree and external-memory skip list (PODS 2016), and HI dynamic partitioning (SIGMOD Record 2025). All of them are motivated by **privacy or forensics**. I found **no work** that uses unique representation to make page images re-derivable for crash recovery or for deduplicating page images. That claim looks like **(c) apparently open**, but this is uncertain. The claimed property itself (a zip tree's shape is a function of keys and ranks) is **(a) known**. It is the defining property of treaps and zip trees and of Golovin's structures.

### Cited Findings
- B-treap (Golovin, ICALP 2009) is the first uniquely represented external-memory B-tree analogue, with depth O(log_B n). Its random bits uniquely determine the memory representation. — [Springer](https://link.springer.com/chapter/10.1007/978-3-642-02927-1_41)
- The B-skip-list (Golovin 2010) is simpler than the B-treap, which "maintains complex invariants and is very complex to implement". It has depth O(log_B n), linear space w.h.p., and supports range queries. — [arXiv 1005.0662](https://arxiv.org/pdf/1005.0662)
- Bender, Farach-Colton, Goodrich and Komlós (SIGMOD Record 54(1), April 2025) present "History-Independent Dynamic Partitioning". They describe B-treaps and B-skip-lists as having "worse performance bounds than B-trees, place restrictions on B, and are more complicated". — [SIGMOD Record PDF](https://sigmodrecord.org/publications/sigmodRecord/2503/pdfs/06_history-bender.pdf)
- Related work:
  - HI packed-memory array ([hi-pma](https://www.cs.williams.edu/~shikha/hi-pma.pdf)).
  - "Anti-Persistence on Persistent Storage: History-Independent Sparse Tables and Dictionaries" ([listing](https://rmarcus.info/dbscholar/papers/h8233546605b773d3)).
- ListDB notes that volatile DRAM indexes must be rebuilt from scratch on recovery. — [OSDI'22](https://www.usenix.net/system/files/osdi22-kim.pdf)

### Inferences
- "Strong history independence for fixed ranks" is **not novel** as a property. A biased rank that depends on learned frequency **breaks** history independence, because the frequency history leaks into the shape. The proposal should state this honestly: shape is a function of (keys, ranks), and ranks encode access history.
- "Re-derivable page images during crash recovery" is the potentially novel *use*. The engine logs only (key, rank) changes, a logical log, and the canonical shape and page layout can be rebuilt deterministically. That would be similar in spirit to logical or physiological logging. It needs care, because the r2 tie-breaker and geometric draws must be logged or derived from a seeded hash of the key, which makes them deterministic. A hash-derived rank would be a design point worth stating.
- The DRAM top region would be rebuilt on restart by re-deriving it from ranks. That is a cleaner story than ListDB's "rebuild from scratch", but it is still a rebuild.

### Gaps
- I did not search for Naor & Teague (STOC 2001), Bajaj & Sion's HIFS or history-independent DBMS work, or Blelloch & Golovin (FOCS 2007, strongly HI hashing). I know of them from memory but did not verify them here.
- I found no paper on "unique representation for deduplicated page images" or "canonical-form recovery". This should be re-checked with more targeted queries before claiming novelty.

## Q5. Persistence and MVCC on treaps or zip trees

### Takeaway
MVCC by path-copying over persistent balanced binary trees is published and benchmarked: P-Trees (Sun, Blelloch, Lim, Pavlo, VLDB 2019), built on PAM. As I recall (not checked in this session), PAM's join-based framework supports treaps as one balancing scheme. Partial persistence for zip trees specifically is not known to be published, but it is a direct corollary. Status: **(a) or (b), with little novelty**.

### Cited Findings
- P-Trees provide snapshot isolation and MVCC for in-memory HTAP using pure, immutable, path-copied binary trees. Each update creates a new root, and a transaction reads a version by grabbing the root pointer. The authors report 4–9× faster than MemSQL and HyPer on TPC-H on 72 cores. — [VLDB'19 PDF](https://db.cs.cmu.edu/papers/2019/p211-sun.pdf); [PAM / P-tree pubs](https://www.cs.ucr.edu/~yihans/publication/ptree/)
- A 2024 HTAP survey notes that path-copying "consumes large memory and CPU resources" per update. — [arXiv 2404.15670](https://arxiv.org/pdf/2404.15670)
- From memory, not verified in this session: "Just Join for Parallel Ordered Sets" (Blelloch, Ferizovic, Sun, SPAA 2016) covers AVL, red-black, weight-balanced and treap balancing under one join-based framework.

### Inferences
- MVCC through partial persistence should be presented as an engineering consequence, not a contribution. One point is specific to the proposal: re-ranking, an unzip plus a zip, copies O(depth) nodes. Frequency-driven rank changes then create *versions* purely from **reads**, which is a write amplification that P-Trees do not have. This must be addressed, for example by keeping rank changes outside the versioned state or batching them.

### Gaps
- I did not search for an explicit "persistent zip tree" or "functional zip tree" paper.

## Q6. Zip trees and zip-zip trees in systems, 2023–2026, and the closest systems to compare against

### Takeaway
I found **no** database or storage-engine use of zip trees or zip-zip trees, and no published concurrent zip tree implementation. The original paper only claims that zip trees are "amenable" to concurrency. Zip-tries (2025) are the main recent derivative, and they are string structures, not storage engines. Using zip-zip trees as a storage engine appears **(c) open**, with the caveat that the search may have missed something.

### Cited Findings
- Zip trees (Tarjan, Levy, Timmel; arXiv 1806.06726, later in ACM TALG): the abstract says their simplicity makes them "especially amenable to concurrent operations". That is a claim, not an implementation. — [arXiv 1806.06726](https://arxiv.org/abs/1806.06726v2)
- Zip-zip trees (Gila, Goodrich, Tarjan, WADS 2023; arXiv 2307.07660, revised 2024) include a biased variant and O(log log n)-bit ranks. — [arXiv 2307.07660](https://arxiv.org/abs/2307.07660); [Goodrich notes](https://www.ics.uci.edu/~goodrich/teach/cs165/notes/ZipZipTrees.pdf)
- Zip-Tries (arXiv 2505.04953) are a 2025 zip-tree-based dynamic string structure, not a storage engine. — [arXiv 2505.04953](https://arxiv.org/pdf/2505.04953)
- Recent concurrent in-memory indexes that serve as alternatives:
  - Concurrent B-skiplist ([arXiv 2507.21492](https://arxiv.org/html/2507.21492v3)).
  - ARCTIC, a lock-free ART (OSDI'26; [PDF](https://www.usenix.org/system/files/osdi26-ni.pdf)).
  - FB+-tree ([arXiv 2503.23397](https://arxiv.org/html/2503.23397v1)).
- "B-trees are back" (TUM) is an argument for B-trees as in-memory indexes. — [PDF](https://www.cs.cit.tum.de/fileadmin/w00cfj/dis/papers/btrees-are-back.pdf)

### Inferences: comparison set for the proposal
- **Primary baselines:**
  1. 2-Tree / Tiered-Indexing, for hot/cold record segregation with two structures.
  2. LeanStore-style buffer-managed B+tree with pointer swizzling, the substrate 2-Tree used.
  3. SINLK, for an ancestor-closed fast region placed by level plus hotness.
- **Algorithmic baselines:**
  - Splay tree, which self-adjusts but writes on reads.
  - Lin et al. learned treap.
  - Chen et al. composite-priority treap.
  - Fu et al. learning-augmented skip list.
  - Golovin B-skip-list or B-treap for the paged layout.
- **LSM / tiered alternatives:** HotRAP, Splaying LSM-trees and RocksDB row cache, which 2-Tree used as a baseline.
- **MVCC baseline:** P-Trees / PAM.

### Gaps
- I did not search specifically for LeanStore variants after 2023, Umbra, Spitfire (SIGMOD'21 three-tier buffer manager), Nemo, or ML-driven DBMS tiering from 2024–2026. These were dropped because of the tool-call budget. Spitfire's multi-tier DRAM/NVM/SSD buffer migration policy in particular should be checked as a baseline.
- I did not search for a "lock-free zip tree" or "concurrent treap" database index specifically.

## Summary table: per-claim novelty verdicts

Each row gives the claimed property, the closest prior work, and the verdict.

- **Rank r1 = Geometric(1/2) + ⌊log2 freq⌋.** Closest prior work: the Gila et al. biased zip-zip tree, Fu et al.'s skip-list level 1+⌊log(np_i)⌋, and Chen et al.'s composite priority. **Verdict: (a) published.**
- **Learned online frequency driving ranks, robust to error.** Closest prior work: Chen et al. (dynamic predictions, robustness term) and Fu et al. (robust to arbitrary errors). **Verdict: (a) or (b).** Online counting with power-of-two crossing is a minor twist.
- **Ancestor-closed top region in DRAM.** Closest prior work: the SINLK single-boundary structure and the hybrid skiplist with upper levels on the host. **Verdict: (b).** The shape is published, but defining it by heap-ordered *learned rank* is not.
- **Rank = tier: one index whose own priority defines the tier, so no second structure or external hotness tracker is needed.** Closest prior work: 2-Tree and Tiered-Indexing (two structures), SINLK (level plus external histogram), Golovin (rank-based packing, no tiers). **Verdict: (c) apparently open.** This is the core defensible claim.
- **Pack subtrees below the boundary into 4 KB pages.** Closest prior work: the Golovin B-treap and B-skip-list, and the Chen et al. B-Treap extension. **Verdict: (b).** It must be shown simpler than or different from the B-treap.
- **O(log f) migrations per record.** Closest prior work: Chen et al.'s O(|log(w′/w)|) update cost. **Verdict: (b).** The bound is essentially known, and reading it as I/O migrations is new.
- **Read-only lookups (vs splay).** Closest prior work: any treap or learned treap with offline or batched weights. **Verdict: (a) or (b) known.** Note that online frequency counting still requires writes, either counter updates or rank changes.
- **O(log log n)-bit ranks.** Closest prior work: Gila et al. **Verdict: (a) published.**
- **Strong history independence for fixed ranks.** Closest prior work: treaps and zip trees by definition, Golovin, and Bender et al. **Verdict: (a) published.** Learned ranks also weaken it.
- **HI and unique representation used for re-derivable page images in crash recovery.** Closest prior work: none found. **Verdict: (c) apparently open (low confidence).**
- **Partial persistence and MVCC snapshots.** Closest prior work: P-Trees / PAM (VLDB 2019). **Verdict: (a) for the mechanism.** The read-induced versioning from rank changes is a new problem, not a new contribution.
- **Zip-zip tree as a DB storage engine at all.** Closest prior work: none found. **Verdict: (c) apparently open.**
