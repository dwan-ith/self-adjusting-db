# Blocking randomized heap-ordered trees (treaps, zip / zip-zip trees, skip lists) while preserving "rank = tier"

Researched 2026-12-08. Publication years are given inline. PDFs were text-extracted locally (pdftotext) where the fetch tool could not read them, so quotes and numbers come from the primary texts unless marked "secondary".

## Q1. B-treaps, B-skip-lists, "B-zip trees": how rank levels map to blocks, I/O bounds, history independence

### Takeaway
There is a direct published precedent for "rank = tier" blocking. Chen et al. (ICML 2025) build a learning-augmented B-tree by cutting a weight-biased treap into maximal same-tier subtrees, where tier = the integer part of the composite priority. They block each tier separately (B-treap style) and get expected depth O(log_B(1/w_x)). Every block holds items of a single tier, and tiers never increase along a root-to-leaf path. Simpler blocking rules come from the B-skip-list (Golovin 2010) and the randomized block search tree (RBST; Safavi & Seybold, arXiv 2023 / WADS 2025): one blocks by level band, the other keeps the top-α priorities of each subtree in one block. I found no published "B-zip tree" or blocked zip / zip-zip tree.

### Cited Findings
**B-treap (Golovin, ICALP 2009)**
- First uniquely represented (UR, i.e. strongly history independent) external-memory structure. Theorem: if B = Ω((ln n)^{1/(1-ε)}), then lookup, insert and delete touch O((1/ε) log_B n) B-treap nodes in expectation, and a range query touches O((1/ε) log_B n + k/B). If B = O(n^{1/2-ε}), depth is O((1/ε) log_B n) w.h.p. and space is linear w.h.p. — [Golovin, B-Skip-List paper, restating Thm 1.1 of the B-treap paper (arXiv 1005.0662)](https://arxiv.org/pdf/1005.0662); [ICALP 2009 record](https://link.springer.com/chapter/10.1007/978-3-642-02927-1_41)
- Golovin's empirical results suggest small constants, "less than 1.5 factor increase in depth", but the structure "maintains complex invariants and is very complex to implement" — [Golovin 2010](https://arxiv.org/pdf/1005.0662)
- Construction (as described secondhand by Safavi & Seybold): the block tree is built bottom-up by repeatedly placing subtrees of a certain size of the associated binary treap into one block. It needs byte-addressable memory for intra-block child pointers and a subtree-size field per key. The non-dynamic implementation had an expected load factor close to 1/3, and the block-size condition (e.g. B = Ω(ln² n)) limits its use — [Safavi & Seybold, arXiv 2303.04722](https://arxiv.org/pdf/2303.04722)

**B-skip-list (Golovin, arXiv 2010)**
- Bounds: lookup, insert and delete take O(log_B n) expected I/Os, range queries O(log_B n + k/B), and space is linear w.h.p. It is uniquely represented: levels are drawn by hashing the element, so deleting and reinserting an element gives it the same level — [Golovin 2010](https://arxiv.org/pdf/1005.0662)
- Level to block mapping (the "partition invariant"): let L_k be the list of elements at level ≥ k. L_k is split into runs, each starting at an element of level ≥ k+1 and containing every element up to the next such element. Each run is stored contiguously across at most ⌈|run|/B⌉+1 blocks. Levels are geometric with q = 1/λ, λ = Θ(B), truncated at log_λ N + 2. Run sizes are geometric with mean about λ. Inter-run pointers are hash labels formed from (minimum key, level) — [Golovin 2010](https://arxiv.org/pdf/1005.0662)

**RBST / "B-Treaps Revised" (Safavi & Seybold, arXiv Mar 2023; WADS 2025, LIPIcs vol. 349)**
- Bounds: searches take O(1/ε + log_α n) expected block reads, updates O(1/ε + log_α(n)/α) block writes (that is O(1/ε) when α = Ω(log n · log log n)), and the load factor is at least 1-ε. It is UR — [arXiv 2303.04722](https://arxiv.org/pdf/2303.04722); [WADS 2025 listing](https://drops.dagstuhl.de/storage/00lipics/lipics-vol349-wads2025/html/LIPIcs.WADS.2025.47/LIPIcs.WADS.2025.47.html)
- Blocking rule: keys are inserted in priority order into a block search tree of array size α. Each internal block stores "those α keys that have the smallest priority values in its subtree", so heap order holds at block granularity. α = 1 is exactly a treap. A secondary "buffer" layer for small subtrees, with fan-out proportional to subtree weight, fixes leaves with load as low as 1/α. Updates are top-down partial rebuilds, not rotations ("rotations in block search trees seem challenging") — [arXiv 2303.04722](https://arxiv.org/pdf/2303.04722)

**Learning-augmented B-treap (Chen et al., "On the Power of Learning-Augmented Search Trees", arXiv 2211.09251 v1 Nov 2022, v3 May 2025, ICML 2025)**
- Composite priority: −⌊log₂ log_B(1/w_x)⌋ plus a U(0,1) tie-breaker. Tier τ_x := |integer part| = log₂ log_B(1/w_x). Construction: (1) build the binary treap; (2) decompose it into maximal subtrees whose items share a tier; (3) make a B-treap of each one (Golovin's Lemma C.1); (4) hang each B-treap's root under the B-tree node that contains the binary parent. "Any item y in the same B-Tree node shares the same tier", and tiers are non-increasing along the search path — [Chen et al.](https://arxiv.org/pdf/2211.09251)
- Theorem C.2 (requires B = Ω(ln^{1/(1-ε)} n) and ‖w‖₁ = O(1)): expected depth O((1/ε) log_B(1/w_x)); insert or delete touches O((1/ε) log_B(1/w_x)) nodes; a weight change w→w' touches O((1/ε)|log_B(w'/w)|) nodes. The bounds hold w.h.p. if B = O(n^{1/2-ε}). Setting w_x = f_x/m gives static optimality O(Σ f_x log_B(m/f_x)) — [Chen et al.](https://arxiv.org/pdf/2211.09251)
- A working-set variant with B = Ω(ln^{1.1} n) and priority −log₂ log_B(1+work(i,x))² + U(0,1) achieves the working-set bound for B-trees — [Chen et al.](https://arxiv.org/pdf/2211.09251)
- Their experiments (n = 1000) count comparisons, not wall-clock time or cache misses. The "b-tree" baseline is a B-tree of order 3 — [Chen et al.](https://arxiv.org/pdf/2211.09251)

**Zip-zip trees (Gila, Goodrich, Tarjan; WADS 2023; arXiv 2307.07660 v2 May 2024, to appear in Algorithmica)**
- Expected depth ≤ ~1.3863 log n − 1 + o(1). Strongly history independent. O(log log n) bits of rank per node w.h.p. Biased zip-zip trees give expected depth O(log(W/w_k)). The paper has no blocked or external-memory variant — [arXiv abstract](https://arxiv.org/abs/2307.07660)
- Biased skip lists (Bagchi, Buchsbaum, Goodrich; ISAAC 2002, Algorithmica 2005) give O(1 + log(W/w_i)) access and are the randomized-biased ancestor that the zip-zip paper cites — [Algorithmica](https://link.springer.com/doi/10.1007/s00453-004-1138-6)

### Inferences
- Chen et al.'s tier decomposition is the published form of "rank = tier". Item tiers are non-increasing along paths, so the set of B-tree nodes with tier ≥ t is ancestor-closed for every t. A DRAM/page split at a tier boundary therefore stays ancestor-closed after blocking. Their tiers are doubly logarithmic (log₂ log_B(1/w)); the team's r1 = Geom(1/2) + ⌊log₂ freq⌋ is singly logarithmic. The decomposition argument does not depend on that choice.
- The RBST rule ("each block = the α highest-rank keys of its subtree") is the most natural blocked zip-zip tree. Order blocks by rank pair (r1, r2) instead of a uniform priority. The minimum rank in a block is ≥ the maximum rank of any descendant block. So the set of blocks whose minimum r1 ≥ τ is ancestor-closed, and at most one "straddling" block per path holds keys on both sides of τ. It stays history independent, because shape depends only on keys and their rank pairs.
- The bounds above assume uniform or i.i.d. priorities and block-size conditions such as B = Ω(ln² n). With geometric ranks there are many ties at small r1 (half the nodes have r1 = 0), and zip-zip breaks those ties with r2. In an RBST-style block that is just a lexicographic order and changes nothing structurally, but the published analyses have not been re-proved for it.

### Gaps
- I found no paper on a "B-zip tree" or blocked zip / zip-zip tree, through 2026 searches.
- The ICALP 2009 B-treap text itself was not read; its construction details come from the secondary descriptions in Safavi & Seybold and Golovin 2010.
- None of these UR / blocked-treap papers reports wall-clock or cache-miss measurements against B+-trees or sorted arrays.

## Q2. Skip-list blocking: promotion probability, node size, measured gains

### Takeaway
The standard blocking is to promote with probability about 1/B and store each run of non-promoted elements as one node. Its guarantees hold only in expectation. Promoting with 1/√B restores high-probability bounds but gives node sizes from Θ(√B/log N) to Θ(√B log N). A modern in-memory B-skiplist (ICPP 2025) uses 2 KB nodes and matches or beats a B-tree on point workloads.

### Cited Findings
- Naive external-memory skip list: promote with probability 1/B and store each promoted element with the run that follows it as a node. It "has optimal search performance only in expectation, not with high probability". With promotion 1/√B the bounds hold w.h.p., with node sizes from Θ(√B/log N) to Θ(√B log N). The write-optimized skip list promotes with 1/B^{1-ε} at the leaves and 1/B^ε above, and gets O(log_B N) point queries w.h.p. and O((log_B N)/B^{1-ε}) amortized updates (Bender, Farach-Colton, Johnson, Mauras, Mayer, Phillips, Xu, PODS 2017) — [Write-Optimized Skip Lists](https://par.nsf.gov/servlets/purl/10027800)
- B-skiplist (Luo, Hao, Wheatman, Pandey, Xu; ICPP 2025): promotion p = 1/(cB). The chosen node is 2048 B (128 key-value pairs) with p = 1/64; sizes from 512 B to 8 KB were swept. Overflowing logical nodes are split into ⌈k/B⌉ linked physical nodes. Maximum height in tests was 5 — [arXiv 2507.21492](https://arxiv.org/html/2507.21492v3)
- B-skiplist results: LLC misses on YCSB Load+C were 1.5E9, versus 2.1E9 for the B-tree and 4.9E9 for Folly's skiplist. Point-workload throughput was 0.9–1.7× that of the B-tree and Masstree, and 3.1–3.3× Folly. Range scans were about 1.4× slower than the B-tree — [arXiv 2507.21492](https://arxiv.org/html/2507.21492v3)
- Cache-sensitive skip list (Sprenger, Zeuch, Leser; DaMoN-area LNCS, 2016/2017): fast lanes pack 16 32-bit keys per 64 B cache line and are searched with SIMD. Upper levels are rebuilt periodically, which blocks reads and writes (per B-skiplist authors) — [CSSL PDF](https://www.informatik.hu-berlin.de/de/forschung/gebiete/wbi/research/publications/2016/cssl.pdf); [arXiv 2507.21492](https://arxiv.org/html/2507.21492v3)

### Inferences
- Zip trees are isomorphic to skip lists with p = 1/2: a node's rank is its skip-list height. Blocking a skip list by "promote with 1/B" is therefore the same as blocking a zip tree by rank bands of width b = log₂ B, using ⌊r1/b⌋ as the level. With 4 KB pages and 16 B entries (B ≈ 256) that is b = 8. With 64 B cache lines and 8 B keys (B = 8) it is b = 3.
- In expectation each band-node holds 2^b keys, but sizes are geometric, so the variance is high. The B-skiplist's linked physical overflow nodes, or the RBST buffers, are the published fixes.

### Gaps
- Deterministic skip lists (Munro, Papadakis, Sedgewick, SODA 1992) were not fetched, so no numbers from them.
- No CSSL speedup figures were extracted.

## Q3. Cache-oblivious layouts (vEB, cache-oblivious B-trees, PMA) for dynamic randomized trees

### Takeaway
On real hardware, B-tree-shaped (cache-line-aware) array layouts beat van Emde Boas layouts. For large n the Eytzinger layout with prefetching is usually fastest. Sorted-array binary search is surprisingly hard to beat because its top levels stay hot in cache and its last log B probes share a cache line.

### Cited Findings
- Khuong & Morin ("Array layouts for comparison-based searching", arXiv 2015/2017, ACM JEA): for small n, branch-free binary search on a sorted array is best. For large n, Eytzinger (BFS order) with prefetching is usually fastest, contradicting Brodal et al. (SODA 2003), who found B-tree and vEB layouts faster. Their best layouts search in 1/2 to 2/3 of the time of std::lower_bound — [arXiv 1509.05053](https://arxiv.org/pdf/1509.05053)
- Same paper: naive binary search on a sorted array was about 3× faster than C++ std::set, a red-black tree (citing Barba & Morin). Branch-free search is about 2× faster than branchy search for n ≤ 2^16 — [arXiv 1509.05053](https://arxiv.org/pdf/1509.05053)
- Same paper, cache model: repeated binary search incurs about log n − log C + 1 misses. The top log(C/B) levels stay cached, and the last log B probes fall in one cache line. vEB (Prokop) is within a factor 4 of an optimal-B B-tree in cache lines touched, but its address arithmetic makes it the slowest layout in cache. Test machine: Intel 4790K, 8 MB L3 — [arXiv 1509.05053](https://arxiv.org/pdf/1509.05053)

### Inferences
- With 2^20 keys, a sorted array of 8 B keys is 8 MB and fits roughly in L3, while a pointer tree with ~40–64 B nodes is 40–64 MB and does not. That explains the team's measured 1.4–4× gap, which is in line with the ~3× Barba & Morin figure. Blocking has to shrink the touched footprint, not just reorder nodes.
- vEB / cache-oblivious B-trees and PMAs (Bender, Demaine, Farach-Colton) assume a fixed or weight-balanced shape. Their dynamic forms rebalance deterministically, which conflicts with history independence and with rank-determined shape. They fit the page-resident subtrees (static between rebuilds) better than the dynamic top tier.

### Gaps
- The cache-oblivious B-tree (Bender, Demaine, Farach-Colton) and PMA papers were not fetched, so no figures from them here.

## Q4. Cache-conscious index node designs: node sizes and speedups

### Takeaway
Modern in-memory indexes use cache-line-multiple nodes (64 B–2 KB) and SIMD or radix dispatch, and beat red-black trees by large factors. In the ART paper, red-black trees are the slowest comparison-based structure. FAST reaches about 50M lookups/s on 64M keys but is read-only.

### Cited Findings
- FAST (Kim et al., SIGMOD 2010): 50M queries/s on a Core i7 with 64M 32-bit (key, rid) pairs, 5× faster than the best prior CPU result. 85M/s on a GTX 280 GPU. It is read-only (secondary: search summary of abstract) — [ACM DOI](https://www.doi.org/10.1145/1807167.1807206)
- ART (Leis, Kemper, Neumann, ICDE 2013): node types Node4/16/48/256. Worst-case node sizes are 52, 160, 656 and 2064 B (16 B header), with ≤ 52 B per key and as low as 8.1 B/key in practice. Lookup ranking, fastest first: hash table ≈ ART > FAST > k-ary > CSB+ > red-black tree. Cycles per lookup: 40/105 (dense/sparse) for ART, 94 for FAST and 44 for the hash table at 65K keys; 188/352, 461 and 191 at 16M keys. Small indexes (65K) are ~10× faster than 256M ones because of caching — [ART paper](https://db.in.tum.de/~leis/papers/ART.pdf)
- k-ary search (Schlegel et al.) cuts comparisons from log₂ n to log_K n, where K keys fit in a SIMD register — [ART paper related work](https://db.in.tum.de/~leis/papers/ART.pdf)
- CSB+-tree (Rao & Ross, SIGMOD 2000) stores one child pointer per node to raise cache-line utilization. pB+-tree authors report that it removes 20% of data-cache stall time, a 1.15× search speedup (secondary) — [CMU-CS-00-177](https://www.pdl.cmu.edu/ftp/Database/CMU-CS-00-177.pdf)
- HOT (Binna et al., SIGMOD 2018) keeps a consistently high fanout and minimal height, and generally beats B-trees, Masstree and ART on speed and space — [HOT PDF](https://15721.courses.cs.cmu.edu/spring2019/papers/08-oltpindexes2/p521-binna.pdf)
- Bw-tree study (Wang et al., SIGMOD 2018) compared it against a skip list, Masstree, an OLC B+-tree and OLC ART. The optimized Bw-tree is 1.1–2.5× the original design — [PDL abstract](https://pdl.cmu.edu/PDL-FTP/Storage/sigmod18-wang_abs.shtml)

### Inferences
- Useful node-size targets: a 64 B line holds 8 × 8 B or 16 × 4 B keys; 256 B (4 lines, prefetched together) is a common B+-tree inner node; 2 KB was the B-skiplist optimum; 4 KB is a disk page.

### Gaps
- Exact Masstree and LeanStore node sizes and throughput tables were not extracted, so no figures for them here.
- ART Figure 10's absolute M-lookups/s values were not machine-readable.

## Q5. Biased / weighted B-trees and how learning-augmented work blocks a biased treap

### Takeaway
Chen et al. block a biased treap per tier with B-treaps. Their bound O(log_B(1/w)) is the B-ary analogue of the biased-search-tree bound O(log(W/w)) of Bent, Sleator & Tarjan (1985).

### Cited Findings
- See Q1 for Theorem C.2 and the four-step construction — [Chen et al.](https://arxiv.org/pdf/2211.09251)
- The biased search trees paper is S. W. Bent, D. D. Sleator, R. E. Tarjan, SIAM J. Comput. 14(3):545–568, 1985 (as cited by Bagchi et al.) — [Biased skip lists](https://link.springer.com/doi/10.1007/s00453-004-1138-6)
- Bose, Douieb, Langerman (SODA 2008) give self-adjusting B-trees and skip lists that are dynamically optimal up to a constant when B is constant (as cited in Chen et al.) — [Chen et al.](https://arxiv.org/pdf/2211.09251)

### Inferences
- With r1 = Geom(1/2) + ⌊log₂ f⌋, band-blocking with width b = log₂ B gives a hot key ⌊log₂ f⌋/b extra levels. Expected block depth should then be O(log_B(W/w)), the same form as Chen et al.'s bound. This is an inference, not a published theorem.

### Gaps
- The biased B-trees paper (Bent, Sleator, Tarjan 1985) and Feigenbaum & Tarjan's biased 2-b trees were not fetched, so their bounds are not given here.

## Q6. Design options for a "blocked zip-zip" that preserves the ancestor-closed tier

### Takeaway
Three published-backed options exist; each is adapted below to zip-zip rank pairs:
- (A) Rank-band nodes: a B-skip-list with level = ⌊r1/b⌋, with τ aligned to a band boundary.
- (B) Top-α-by-rank blocks (RBST).
- (C) Per-tier subtree packing (Chen et al. / B-treap).

All three keep the DRAM set {r1 ≥ τ} ancestor-closed, exactly or up to one straddling block per path. Option (A) is the simplest; (B) has the best proven load and write bounds.

### Cited Findings
- Option A precedent: B-skip-list level partitions — [Golovin 2010](https://arxiv.org/pdf/1005.0662); expectation-only caveat — [Bender et al. PODS'17](https://par.nsf.gov/servlets/purl/10027800); practical 2 KB nodes — [B-skiplist ICPP'25](https://arxiv.org/html/2507.21492v3)
- Option B precedent: block = α smallest-priority keys in subtree; load ≥ 1-ε with buffers — [Safavi & Seybold](https://arxiv.org/pdf/2303.04722)
- Option C precedent: decompose by tier, then B-treap per tier — [Chen et al.](https://arxiv.org/pdf/2211.09251)

### Inferences
- **(A) Band nodes.** A node at band k holds a maximal key-run of keys with ⌊r1/b⌋ = k between two consecutive keys of higher band: a sorted array of separators plus child pointers. The engine already has the rank needed: ⌊r1/b⌋. The r2 tie-breaker is no longer needed to define structure, since ties inside a band become array order. If τ is a multiple of b, then {r1 ≥ τ} is exactly a union of whole band-nodes and is ancestor-closed. Search is a SIMD or branch-free array search per node. Expected visits drop from ~1.39 log₂ n (~28 at 2^20) to ~log_B n + O(1), e.g. ~3–4 nodes with b = 8. Risks: geometric run lengths, so nodes need overflow chaining (B-skiplist style); and access-frequency changes move a key between bands, a delete plus reinsert, as in Chen et al.'s "weight update touches O(|log_B(w'/w)|) nodes".
- **(B) RBST-style.** Each block holds the α keys with the largest (r1, r2) in its subtree. τ can be arbitrary, with one straddling block per path. Load factor and write bounds are proven, but updates need the top-down partial-rebuild algorithm rather than zip/unzip.
- **(C) Per-tier packing.** Keep the binary zip-zip tree logically. Physically pack each maximal same-tier subtree (or fixed-height pieces of it) into cache-line or page nodes, B-treap / vEB style. It is easiest to retrofit onto the existing zip/unzip code, but the B-treap is "very complex to implement", and binary search within a node is still pointer-like unless nodes are re-laid out as implicit arrays.
- **"Node = subtree of fixed height h."** This option has no direct precedent beyond vEB / B-treap packing. Randomized zip trees have unbalanced heights, so fixed-h nodes vary widely in fill. Bands in rank space (A) or top-α in rank (B) give better-controlled sizes.
- A hybrid also falls out: binary zip-zip top tier in DRAM (small, hot, high-rank), with band-blocked or RBST-blocked pages below τ. In-node search can use Eytzinger order or a 16-key SIMD compare per 64 B line.

### Gaps
- No published wall-clock measurements exist for any blocked treap, zip or zip-zip structure against a sorted array or B+-tree. The closest proxies are the B-skiplist (0.9–1.7× a B-tree's point throughput, ICPP 2025) and ART's ordering (red-black tree slowest, compact SIMD/radix nodes near hash-table speed, ICDE 2013).
- Expected visits for option (A) are the researcher's estimate from the log_B n bounds, not a measurement.
