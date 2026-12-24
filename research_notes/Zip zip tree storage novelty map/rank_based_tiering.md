# Rank-based tiering: has "rank = tier" been published?

Hypothesis under test ("rank = tier"): in one randomized or rank-based search structure (zip tree / skip list / treap-like), the nodes with rank >= tau form an ancestor-closed top subtree pinned in DRAM, lower subtrees live on SSD pages, and a hot key's rank is raised so the key itself moves into the DRAM top. That makes promotion a re-ranking of the key inside the one structure, not a copy into a separate cache.

Labels used below: **[V]** = verified from text read in this session (paper PDF, abstract, or publisher page). **[S]** = taken from a search-result summary or abstract only. **[I]** = my inference or background knowledge, not verified in this session.

Summary inventory table (details and citations in the sections below):

| Design | Unit | Placement rule | Fast set ancestor-closed? | Promotion = re-rank in structure, or copy? | Distance from "rank = tier" |
|---|---|---|---|---|---|
| Hybrid skiplist (Choe et al., SRC 2019) / HybriDS (SPAA'22) | skiplist node levels; B+tree nodes | static level threshold sized to the last-level cache (LLC) | Yes (top levels) | none (base design) | Same static split; memory tiers are cache/host vs near-memory processing (NDP/NMP) memory, not DRAM vs SSD |
| **Hybrid *biased* skiplist (Choe, Herlihy, Moreshet, Bahar, MICRO'19 SRC)** | skiplist node | level threshold, plus per-node popularity from a timestamp log | Yes (upper levels) | **Re-rank: hot node promoted one level at a time until it enters the host portion; predecessor demoted** | **Closest prior art: same mechanism, but on an NDP architecture, as a 2-page student abstract, with no SSD/page layer and no zip tree** |
| NV-Skiplist (Cluster Computing 2019) | skiplist levels | bottom level in NVM, upper levels in DRAM | Yes | No (deterministic balancing) | Static level split only |
| FPTree, NV-Tree, LB+-tree, DPTree, uTree, NBTree | B+tree node | all inner nodes in DRAM, leaves in PM | Yes (all inner nodes) | No | Static level split, no hotness |
| SINLK (arXiv 2507.18559, 2025) | B+tree / radix-tree node | level cap plus leaf access counters; hot leaf pulls its whole root path into DRAM | **Yes, explicitly ("single-boundary")** | Node migration between tiers; key positions unchanged | Ancestor-closed and hotness-driven, but by moving the node, not re-ranking the key |
| Biased skip lists (Bagchi et al. 2005; Ergun et al. 2001) | key height | weight / recency determines height | n/a (no tiering) | Re-rank (height follows weight) | Gives the "hot key gets raised" half, with no storage tiers |
| Splay-list (DISC 2020), CBTree | node height / depth | access counts | n/a | Re-rank | Same: re-ranking without tiering |
| Biased search trees (BST 1985); biased a,b-trees (Feigenbaum–Tarjan 1983) | leaf depth | weight | n/a | Re-rank (depth from weight); a,b version targets paged external memory | Re-ranking for paged memory, but not a memory/SSD split |
| Sherk k-ary self-adjusting trees (1989/1995); Belga B-trees (2019) | key within k-ary/B-tree node | access-driven restructuring | n/a | Re-rank toward the root | Same: no tier mapping |
| 2-Tree (CIDR'23) / Tiered-Indexing (VLDBJ'25) | record | probabilistic up-migration on access; clock-based down-migration | n/a (two separate trees) | Record moves to a different tree | Hot records leave the structure, not "up inside it" |
| Bf-Tree (PVLDB'24) | record in a variable-size mini-page | caching of a page subset | buffer-pool cache | Copy/cache | Cache, not re-rank |
| Siberia (PVLDB'14), anti-caching (H-Store) | tuple | offline classification / LRU | hot index covers hot tuples only | Move to a cold store | Separate stores |
| LeanStore (ICDE'18) | page | swizzling plus cooling stage | [I] effectively ancestor-closed (a child can be swizzled only through its parent) | Page caching | Page cache that respects the tree, no re-ranking |
| PrismDB (ASPLOS'23), HotRAP (ATC'25) | object / record | clock popularity, record hotness | n/a | Migration between LSM tiers | Multiple structures/tiers |
| SINLK's comparison baselines MEMTIS / page-level tiering, NEMO (OSDI'26) | OS page | hardware or PEBS sampling | No | Page migration | Structure-oblivious |

## Skip-list tiering: upper levels in fast memory, lower levels in slow memory, and promotion of hot keys

### Takeaway
A static "top skiplist levels in fast memory, bottom levels in slow memory" split is published several times (NV-Skiplist for DRAM/NVM; the hybrid skiplist and HybriDS for cache vs near-memory processing). The specific twist "promote a hot node's height so it crosses into the fast-memory upper portion" is also published: the **hybrid biased skiplist** (Choe, Herlihy, Moreshet, Bahar, MICRO 2019 Student Research Competition abstract). That is the closest prior art to "rank = tier" found. Its fast/slow boundary, however, is host cache/main memory vs NDP vaults, not DRAM vs SSD pages. It is a skiplist rather than a zip tree, has no page/block layout for the lower part, and is a 2-page SRC abstract with no analysis. The later full paper, HybriDS (SPAA 2022), dropped the biased variant and lists self-adjusting promotion only as future work.

### Cited Findings
- **[V] Hybrid skiplist / hybrid biased skiplist (MICRO'19 SRC).** "The frequently-traversed higher levels of the skiplist are maintained as a lock-free skiplist, taking advantage of the host cache. The remaining lower levels are implemented as an NDP-based skiplist." The number of host-side levels "is determined by a software parameter that is set based on the cache and total skiplist size; this 'pins' the high-level nodes in cache." In the biased variant, "popular nodes in the NDP-based portion are promoted one level at a time, until reaching the lock-free portion. After a node is promoted, the predecessor node at the promoted level is demoted, so that the skiplist remains balanced. Popularity is determined by a short log of operation timestamps on each node." The name comes from Bagchi et al.'s biased skiplist. On Zipfian data (100 hot keys, skew 0.99) the biased variant reached 2.1x the throughput of a host lock-free skiplist; on uniform data it was slower than the plain hybrid because of popularity-tracking overhead. — [Choe, Herlihy, Moreshet, Bahar, "Hybrid Skiplist: Combining the Best of Near-Data-Processing and Lock-Free Algorithms" (MICRO'19 SRC)](https://cs.brown.edu/people/rbahar/papers/micro19_SRC-hybrid-skiplist.pdf)
- **[V] HybriDS (SPAA 2022), full paper.** It splits skiplists and B+trees into "a host-managed portion consisting of higher levels" and "an NMP-managed portion consisting of the remaining lower levels". The split point is chosen "such that the entire host-managed portion can fit within the last-level cache". For skiplists, the top-k levels are sized as about 2^k · sizeof(Node) ≈ LLC. The hybrid B+tree put the top 6 of 9 levels on the host side. Under the limitations heading, highly skewed workloads hurt because hybrid structures "always force lower-level nodes to remain in NMP-managed memory". The proposed fix is "self-adjusting algorithms (e.g., biased skiplists, splay-lists, CBTree) to dynamically push frequently accessed nodes to the host-managed region" (future work). — [Choe, Crotty, Moreshet, Herlihy, Bahar, "HybriDS: Cache-Conscious Concurrent Data Structures for Near-Memory Processing Architectures", SPAA'22](https://jiwon-choe.github.io/spaa2022-choe.pdf)
- **[S] NV-Skiplist.** It "constructs its bottom layer in non-volatile memory to maintain data persistence and support range scans" and builds "its upper layers in DRAM". It uses a selective persistence policy ("only the last level ... in NVRAM"), stores leaf keys unsorted, and uses deterministic rather than probabilistic balancing. It reports up to 48% over wB+-tree, measured on an emulator. — [Cluster Computing, DOI 10.1007/s10586-019-02925-1](https://link.springer.com/article/10.1007/s10586-019-02925-1)
- **[S] UPSkipList** (Waterloo thesis, Chowdhury) is described as a PMEM-resident lock-free skiplist derived from Herlihy et al. No DRAM upper-level split or hot-key promotion was found in the summaries. — [UWSpace](https://uwspace.uwaterloo.ca/items/329222a5-2f42-4b54-92a7-7ee077718632)
- **[S] ListDB (OSDI'22)** notes that hybrid designs keep a volatile DRAM index that must be rebuilt after a failure. That is the general pattern, not hot-key promotion. — [OSDI'22 Kim et al.](https://www.usenix.net/system/files/osdi22-kim.pdf)
- **[S] Biased skip lists.** Access time is O(1 + log(W/w_i)) for item weights w_i, with deterministic and randomized versions. — [Bagchi, Buchsbaum, Goodrich, Algorithmica 42 (2005)](https://link.springer.com/doi/10.1007/s00453-004-1138-6). An earlier version is Ergun, Sahinalp, Sharp, Sinha, "Biased Skip Lists for Highly Skewed Access Patterns" (ALENEX 2001), where a key's rank is the number of distinct keys accessed since its last access and search takes O(log r(k)) expected time (search-result summary; see the same search results/[dblp](https://dblp.dagstuhl.de/rec/journals/algorithmica/BagchiBG05.html)).
- **[S] Splay-list (DISC 2020, Distributed Computing 2023).** Element heights change with use: frequently accessed elements rise and rarely accessed ones drop. It gives amortized order-optimal bounds for some operations and is concurrent. The CBTree is described as the only earlier concurrent distribution-adaptive design. — [arXiv 2008.01009](https://arxiv.org/abs/2008.01009)

### Inferences
- [I] Ancestor-closure in skiplists is automatic. Level >= tau is a subset of level >= tau-1, and a node at height h appears in every level below h, so "levels >= tau in fast memory" is the skiplist analogue of an ancestor-closed top. The hybrid biased skiplist therefore already realizes "rank (height) raised => enters the fast tier" in a skiplist.
- [I] For a novelty claim, "rank = tier with hot-key re-ranking" as a general idea is **not novel in skiplists** (MICRO'19 SRC). What may still be new:
  - the zip-tree/treap formulation, where rank determines tree depth through heap order;
  - applying it to DRAM vs SSD pages instead of cache vs NDP vaults;
  - a page-layout scheme for the sub-threshold subtrees;
  - an analysis (expected DRAM footprint, I/O bounds under skew);
  - full persistence and recovery.
- [I] The MICRO SRC is a 2-page, non-archival-style student abstract. It still counts as public prior art and should be cited.

### Gaps
- I could not find a skiplist design that places upper levels in DRAM and **SSD-resident** lower levels while promoting hot keys' heights. None was found.
- PMSkiplist and "S3 SkipList" could not be verified. No primary source was retrieved, so I make no claim about them.
- I did not check whether Choe's PhD thesis (Brown) develops the biased hybrid skiplist further.

## Hybrid DRAM/NVM/CXL B-trees and indexes that place inner levels in fast memory

### Takeaway
The persistent-memory B+tree line (NV-Tree, FPTree, DPTree, LB+-tree, uTree, NBTree) uses a static rule: all inner nodes in DRAM, leaves in PM. That set is trivially ancestor-closed but not hotness-driven. SINLK (2025) is the most sophisticated version. It keeps an explicitly ancestor-closed fast-memory set ("single-boundary structure"), driven by per-leaf access counters, and a hot leaf pulls its entire root path into DRAM. In all of these, promotion **migrates nodes between memory tiers**. None changes a key's position or rank in the tree.

### Cited Findings
- **[V] SINLK (Zhao, Dong, Wu, Chen; arXiv 2507.18559).** It does tree-aware, node-grained placement on CXL heterogeneous memory for a B+tree and a radix tree, reporting up to 71% higher throughput and 81% lower P99 than MEMTIS and HM-optimized indexes. Its rules:
  - It requires that "all ancestors of a fast memory node should be placed in fast memory" (single-boundary structure).
  - A new node is allocated in fast memory only if its level is below a cap L_fast and its parent is already in fast memory.
  - Only leaves carry access counters. A periodic cooler halves them, and thresholds come from a log-histogram.
  - A hot leaf in slow memory triggers promotion of its slow ancestors along the path.
  - An internal node is demoted only after all its children are in slow memory.
  - Tracking is per access, not PEBS sampling; sampling is listed as future work.
  - Key positions are not changed by placement.
  — [arXiv abs](https://arxiv.org/abs/2507.18559), [arXiv HTML](https://arxiv.org/html/2507.18559)
- **[V, via SINLK related work]** NV-Tree, FPTree, DPTree, LB+-Trees, uTree and NBTree are grouped as PM indexes that place internal nodes in fast memory and leaves in slow memory. SINLK argues that this static placement ignores fast-memory capacity and workload changes. — [SINLK HTML §2.3](https://arxiv.org/html/2507.18559)
- **[S]** NV-tree and FP-tree "store internal tree nodes in DRAM and leaf nodes in NVMM", and internal nodes are rebuilt from the leaves after a crash. — quoted in a search summary of [OSDI'22 ListDB / related](https://www.usenix.net/system/files/osdi22-kim.pdf)
- **[V]** In the HybriDS hybrid B+tree, the top levels go host-side and the rest to NMP vaults by fixed level, with no hotness promotion. — [SPAA'22](https://jiwon-choe.github.io/spaa2022-choe.pdf)
- **[S] NEMO (OSDI 2026)** is a hardware memory-telemetry engine in the memory controller. It feeds Linux, HeMem and MEMTIS page tiering and finds hot pages 2-10x faster than baselines. It is page-level and structure-oblivious, not an index. — [USENIX OSDI'26](https://www.usenix.org/conference/osdi26/presentation/li-shihang). Note: an unrelated "Nemo" (ASPLOS'26, arXiv 2603.09605) is a flash cache for tiny objects — [arXiv](https://arxiv.org/html/2603.09605). I did not find a 2026 arXiv "Nemo" index-tiering paper matching the brief.

### Inferences
- [I] SINLK is the closest "ancestor-closed, hotness-driven DRAM top subtree" design for B-trees. The difference from rank = tier is fundamental. In SINLK the tree shape is fixed by the B+tree algorithm and the DRAM set is a migrated **subset of nodes**. In rank = tier, the DRAM set is defined by key rank (a structural property), and hotness changes the **structure** by re-ranking, so membership follows from the rank with no separate placement metadata.
- [I] A B+tree cannot "raise" a hot key without duplicating it, because keys live in leaves. That is why the B-tree tiering literature migrates nodes or records instead.

### Gaps
- I did not verify per-paper details of FPTree, NV-Tree, LB+-tree or DPTree from their own PDFs in this session; I relied on SINLK's grouping. No evidence was found that any of them promotes hot leaves or records up the tree.

## Hot/cold separation in OLTP, and hot records moved up inside a single tree

### Takeaway
The OLTP hot/cold line migrates records or pages **between separate structures or into a cache**. Examples are Siberia, anti-caching, 2-Tree / Tiered-Indexing, Bf-Tree mini-pages, LeanStore page swizzling and cooling, PrismDB, and HotRAP. None repositions a hot record higher inside a single tree so that its new depth determines its tier. "Move hot keys up inside one tree" exists only in the self-adjusting-tree literature (Sherk's k-ary splaying, Belga B-trees, CBTree, splay-list), and none of that work maps depth to a memory/storage tier. The one exception is the NDP hybrid biased skiplist above.

### Cited Findings
- **[S] 2-Tree (CIDR 2023; Zhou, Yu, Graefe, Stonebraker).** It uses two physical trees, a memory-optimized top tree for hot records and a disk-oriented bottom tree for cold records, with record-level migration. Up-migration is probabilistic on fetch from the bottom tree; down-migration uses a clock/second-chance policy. It reports 15x (B+tree) and 20x (LSM) memory-utilization gains and up to 1.7x throughput on Zipfian IO-bound workloads. Motivation: "an index block often has a small number of hot records and a larger number of cold ones." — [CIDR'23 PDF](https://www.vldb.org/cidrdb/papers/2023/p57-zhou.pdf)
- **[S] Tiered-Indexing (VLDB Journal 34:45, 2025; Zhou, Hao, Yu, Stonebraker).** It generalizes 2-Tree to hash tables (2-Hash), heap files, and an N-tier LSM (BiLSM-tree), with consistent migration under concurrency via optimistic lock coupling. — [Springer](https://link.springer.com/10.1007/s00778-025-00928-6), [MIT DSpace](https://dspace.mit.edu/handle/1721.1/162344)
- **[S] Bf-Tree (PVLDB 17(11), 2024; Hao, Chandramouli).** A variable-length buffer pool of "mini-pages" caches a chosen subset of a disk page, enabling record-level caching, buffered updates and range-gap caching. — [PVLDB PDF](https://vldb.org/pvldb/vol17/p3442-hao.pdf)
- **[S] Siberia (Hekaton; Eldawy, Levandoski, Larson, PVLDB 2014).** Cold records migrate to a separate cold store, and in-memory indexes cover only hot tuples. Bloom and adaptive range filters avoid cold-store reads. Throughput loss is 7-14%. — [MSR](https://www.microsoft.com/en-us/research/publication/trekking-through-siberia-managing-cold-data-in-a-memory-optimized-database/), [PVLDB](https://www.vldb.org/pvldb/vol7/p931-eldawy.pdf)
- **[S] Anti-caching (H-Store; DeBrabant et al.).** It tracks accesses per tuple with an LRU embedded in each tuple and evicts the coldest tuples to disk. — [H-Store PDF](https://hstore.cs.brown.edu/papers/hstore-anticaching.pdf)
- **[S] LeanStore (Leis et al., ICDE 2018).** Pointer swizzling replaces hash-table page lookups, giving near in-memory B-tree performance. — [paper](https://db.in.tum.de/%7Eleis/papers/leanstore.pdf). [I] From background knowledge (not re-read this session): LeanStore unswizzles random pages into a FIFO "cooling" stage, and a page can be unswizzled only once its children are unswizzled. That makes the in-memory set effectively ancestor-closed, but it is page caching with no re-ranking.
- **[V] PrismDB (ASPLOS 2023).** Hot objects sit in slab files on NVM and cold objects in a sorted log on flash. Popularity comes from a clock algorithm, and a cost-benefit compaction moves data between tiers. — [PrismDB PDF](https://www.cs.princeton.edu/~mfreed/docs/prismdb-asplos23.pdf)
- **[S] HotRAP (ATC'25).** It promotes and retains hot records in the fast tier of a tiered-storage LSM, tracked with a small auxiliary LSM (RALT). — [arXiv 2402.02070](https://arxiv.org/html/2402.02070v2)
- **[S] Sherk, "Self-adjusting k-ary search trees".** It was a WADS 1989 paper (LNCS 382) and appeared in J. Algorithms 19(1):25-44, 1995; Sherk's 1989 Toronto PhD has the same theme. It introduces k-splaying with amortized O(log2 n) node reads per operation. I could not access the full text. — [dblp thesis](https://dblp.org/rec/phd/ca/Sherk89.html), [Springer/WADS via unpaywall](https://unpaywall.org/10.1007%2F3-540-51542-9_32)
- **[S] Belga B-trees (arXiv 1903.03560).** These are self-adjusting external-memory trees that adapt to the online query distribution through splits and joins, related to the working-set bound. The abstract does not explicitly say "toward the root", which came from a search summary. — [arXiv](https://arxiv.org/abs/1903.03560)
- **[S]** The CBTree is a counting-based concurrent self-adjusting tree. Splaying every access makes the root a hot spot. — [CBTree](https://typeset.io/pdf/the-cb-tree-a-practical-concurrent-self-adjusting-search-2l4xu5jywg.pdf)

### Inferences
- [I] In 2-Tree / Tiered-Indexing the closest analogue of "promotion" is migration to a different tree. That costs a second index lookup on a top-tree miss and maintains two structures. Rank = tier keeps one structure and one search path, with the DRAM part as a prefix of every path.
- [I] I found no published "move-to-root B-tree" or "B-tree with frequency-ordered keys in inner nodes" used for DRAM/SSD tiering.

### Gaps
- I did not verify LeanStore's cooling details or the ancestor-closure claim from the text in this session.
- I found no source for a design literally named "Hot-cold B-trees", "HAC/dual buffering" for indexes, or "Bε-tree caching" with re-ranking. Nothing was found. I did not spend more searches on these.

## Biased B-trees and weight-balanced external-memory trees

### Takeaway
Biased search trees have existed since the early 1980s. Bent–Sleator–Tarjan biased 2,b trees give depth that follows from weight, and Feigenbaum–Tarjan biased a,b trees extend this explicitly to **paged external memory**. So "a heavier (hot) key sits shallower" is old. These are single-tier analyses, though: they minimize page accesses on one storage level and do not assign the shallow portion to a different, faster memory. No external-memory biased tree used as a DRAM/SSD tiering mechanism was found.

### Cited Findings
- **[S] Feigenbaum & Tarjan, "Two new kinds of biased search trees", Bell System Technical Journal 62(10):3139-3158 (1983).** It introduces biased a,b trees, which generalize Bent–Sleator–Tarjan biased 2,b trees and are "suitable for use in paged external memory, whereas previous kinds of biased trees are suitable for internal memory". It also introduces pseudo-weight-balanced trees. A later survey notes that a space-efficient biased (a,b)-tree is left open. — [Princeton](https://collaborate.princeton.edu/en/publications/two-new-kinds-of-biased-search-trees/), [dblp](https://dblp.org/rec/journals/bstj/FeigenbaumT83), [survey: Towards Lazy B-Trees, arXiv 2507.00277](https://arxiv.org/pdf/2507.00277)
- **[S] Bent, Sleator, Tarjan, "Biased search trees", SIAM J. Computing (1985).** The full-text PDF is listed in the search results. — [typeset PDF](https://typeset.io/pdf/biased-search-trees-4940a6d3j8.pdf), [Princeton](https://collaborate.princeton.edu/en/publications/biased-search-trees/). [I] From background knowledge: each item gets rank about floor(log2 w_i) and leaves sit at depth O(log(W/w_i)). Rank-driven depth is the same principle that zip trees use with random ranks.
- **[S]** Biased skip lists (Bagchi et al. 2005) are the skiplist counterpart. They are cited above and named as the inspiration for the hybrid biased skiplist. — [Algorithmica](https://link.springer.com/doi/10.1007/s00453-004-1138-6)

### Inferences
- [I] Rank = tier can be framed as "biased tree + threshold cut". Biased trees give hot keys high rank, hence shallow depth. Cutting at rank tau yields an ancestor-closed top whose size can be bounded, and that top is pinned in DRAM. The individual parts are known. Combining them in a zip-tree/treap with DRAM vs SSD pages, plus rank raising as the promotion operation, has prior art only in the NDP-hybrid biased skiplist SRC (2019).
- [I] Recommended positioning: cite the MICRO'19 SRC hybrid biased skiplist and HybriDS (SPAA'22) as the direct precursors, SINLK (2025) as the ancestor-closed node-migration alternative for B+trees, 2-Tree / Tiered-Indexing as the two-structure alternative, and biased trees (BST'85, FT'83, BBG'05) as the theory of rank-by-weight. Possible novelty lies in:
  - the zip tree specifically;
  - SSD page packing of sub-tau subtrees;
  - formal expected-DRAM-footprint and I/O bounds under Zipf;
  - crash consistency;
  - an empirical comparison against SINLK-style node migration and 2-Tree.

### Gaps
- I found no external-memory biased tree deployed as a cache or tiering mechanism in a database system.
- I did not search for zip-tree- or treap-specific tiering papers (Tarjan, Levy, Timmel "Zip trees" 2019/2021) in this session. Another researcher may cover zip-tree prior art. I did not see any tiering use of zip trees in passing.
