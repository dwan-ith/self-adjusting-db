# Zip Trees and Zip-Zip Trees: Literature and Implementation Landscape (as of Dec 2026)

Method note: primary texts of both founding papers were downloaded and text-extracted (pdftotext) and grepped for concurrency/disk/external/B-tree/cache/block/history/persist/weight terms. Citation lists came from the Semantic Scholar Graph API (citations endpoint, both papers). GitHub was searched with `gh search repos` ("zip tree", "ziptree", "zip-zip", "zipzip") and `gh search code`. DBLP (bot-blocked) and Google Scholar were not reachable, so citation coverage depends on Semantic Scholar plus web search.

## Q1. What do the Tarjan-Levy-Timmel and Gila-Goodrich-Tarjan papers actually contain? Do they mention external memory, B-trees, blocking, caching, or tiers?

### Takeaway
Both papers are about in-memory (pointer-based) binary search trees. Neither mentions external memory, disk, B-trees, blocking, caches, or storage tiers. The only "external" in the zip-zip paper is the **external (leaf-oriented) representation** of a BST, used for things like Merkle trees, not the external-memory model. Both papers name concurrency as promising future work and say it was not done.

### Cited Findings
**Zip Trees (Tarjan, Levy, Timmel; arXiv 1806.06726; WADS 2019; ACM TALG 17(4), 2021, doi:10.1145/3476830)**
- A zip tree is a BST that is max-heap-ordered by rank, "with rank ties broken in favor of smaller keys." Ranks are geometric, not uniform as in treaps. Insertion and deletion are done by unzipping and zipping paths, not by rotations. — [arXiv 1806.06726v4 PDF](https://arxiv.org/pdf/1806.06726v4)
- Main theory results: "only O(log log n) bits (with high probability)" are needed to represent the largest rank, and zip trees are "naturally isomorphic to skip lists," simplifying Dean and Jones' mapping. — [arXiv 1806.06726v4](https://arxiv.org/pdf/1806.06726v4)
- History independence: "a zip tree is history-independent: its structure depends only on the nodes it currently contains (and their ranks)." — [arXiv 1806.06726v4](https://arxiv.org/pdf/1806.06726v4)
- Concurrency: "The third author developed a preliminary, lock-based implementation of concurrent zip trees in his senior thesis [12]. We plan to develop a non-blocking implementation." Ref [12] is S. Timmel, "Zip Trees: A new approach to concurrent binary search trees," Senior Thesis, Dept. of Mathematics, Princeton, 2017. — [arXiv 1806.06726v4](https://arxiv.org/pdf/1806.06726v4)
- The acknowledgments thank Dominik Kempa "for providing us with C++ zip-tree implementations, benchmarks." — [arXiv 1806.06726v4](https://arxiv.org/pdf/1806.06726v4)
- A grep of the full text for disk, external, B-tree, cache, and memory found no external-memory or storage discussion. — [arXiv 1806.06726v4](https://arxiv.org/pdf/1806.06726v4)

**Zip-zip Trees (Gila, Goodrich, Tarjan; WADS 2023, LNCS 14079 pp. 474–492, doi:10.1007/978-3-031-38906-1_31; arXiv 2307.07660, v1 14 Jul 2023, v2 3 May 2024; journal version in Algorithmica, doi:10.1007/s00453-025-01364-2)**
- **Rank pairs:** each key gets r = (r1, r2). r1 is geometric as in zip trees, and r2 is "an integer chosen uniformly at random, e.g., in the range [1, log^c n], for c ≥ 3." Pairs are compared lexicographically. Expected node depth is at most 1.3863 log n − 1 + o(1), compared with 1.5 log n + O(1) for zip trees. — [arXiv 2307.07660v2](https://arxiv.org/pdf/2307.07660v2)
- The smallest and largest keys both have expected depth at most 0.6932 log n + γ + o(1), which removes the small-key bias. The name comes from the fact that a zip-zip tree "can be viewed as a zip tree comprised of little zip trees." — [arXiv 2307.07660v2](https://arxiv.org/pdf/2307.07660v2)
- **Compactness:** O(log log n) metadata bits per node w.h.p. The **just-in-time (JIT)** variant builds r2 "bit by bit as needed to break ties," for an expected O(1) bits per node. Experiments measured 3.166 bits per node, but JIT gives up history independence. With tiny pointers (Bender et al.), all non-key data takes O(n log log n) bits w.h.p. — [arXiv 2307.07660v2](https://arxiv.org/pdf/2307.07660v2)
- **History independence:** zip-zip trees (with static r2) are strongly history independent, while treaps and RBSTs are only weakly so. — [arXiv 2307.07660v2](https://arxiv.org/pdf/2307.07660v2)
- **Biased variant (how weights enter ranks):** "r1 is ⌊log wk⌋ + Xk, where Xk is drawn independently from a geometric distribution," and r2 is uniform in [1, log^c n]. Expected depth is O(log(W/wk)). Ranks stay O(log log n) bits assuming polynomial weights. Weight changes are handled by delete and reinsert. The structure is dual to the Bagchi-Buchsbaum-Goodrich biased skip lists but has exactly n nodes. It is suggested as the auxiliary structure in link-cut trees. — [arXiv 2307.07660v2](https://arxiv.org/pdf/2307.07660v2)
- **Persistence:** "partially persistent" through Driscoll-Sarnak-Sleator-Tarjan fat nodes and node splitting, with O(log n) amortized updates, O(log n) queries in past versions, and O(n) space w.h.p. (Theorem 6). This is data-structure persistence (versioning), not durability or NVM. — [arXiv 2307.07660v2](https://arxiv.org/pdf/2307.07660v2)
- **"External zip-zip trees"** means the external (leaf-oriented) BST representation, "useful in some applications, e.g., Merkle trees." It is not external memory. — [arXiv 2307.07660v2](https://arxiv.org/pdf/2307.07660v2)
- **Concurrency:** "Zip trees and by extension zip-zip trees would similarly work well in a concurrent setting, since most updates affect only the bottom of the tree … although such an implementation is not explored in this paper." The future-work section adds that "there remains no known non-blocking implementation." — [arXiv 2307.07660v2](https://arxiv.org/pdf/2307.07660v2)
- A full-text grep found no occurrence of disk, I/O, B-tree, cache, block, or tier in an external-memory sense. — [arXiv 2307.07660v2](https://arxiv.org/pdf/2307.07660v2); [arXiv abstract page](https://arxiv.org/abs/2307.07660)

### Inferences
- The biased rank rule (log-weight plus geometric) is the skip-list "promote by weight" idea moved into BST ranks. A blocked or tiered variant would have to choose how rank bands map to blocks or tiers, and neither paper does this.
- "Persistent" in the zip-zip title is the DSST versioning sense. It should not be read as persistent memory or on-disk.

### Gaps
- Timmel's 2017 Princeton senior thesis was not retrieved, so its locking scheme and benchmarks are unverified.
- The Algorithmica journal version was not read. It may add material beyond arXiv v2.

## Q2. Who cites these papers, and what do they do with zip trees?

### Takeaway
About 18 citing works for Zip Trees and 6 for Zip-zip Trees are indexed in Semantic Scholar. Almost all are theory, PL/verification, or parallel in-memory BST work. The only citing work that touches external memory is **Zip-Tries** (Eppstein, Gila, Goodrich, Kitagawa, ACDA 2025). Its external-memory part is a parallelized **string B-tree**, an existing structure, not a blocked zip tree.

### Cited Findings
Citing works from Semantic Scholar, citations of Zip Trees ([API](https://api.semanticscholar.org/graph/v1/paper/arXiv:1806.06726/citations)) and of Zip-zip Trees ([API](https://api.semanticscholar.org/graph/v1/paper/arXiv:2307.07660/citations)):
- **Zip-Tries: Simple Dynamic Data Structures for Strings**, Eppstein, Gila, Goodrich, Kitagawa, ACDA 2025, arXiv 2505.04953. Dynamic string tries with O(log log n + log log(k/α)) metadata bits per node, O(k + log n) search, and parallel variants with O(log n) span. It also applies the techniques to "an existing external-memory string data structure, the string B-tree," giving O(log_B n) I/O span in the PEM model. The string B-tree is not built from zip trees. — [arXiv 2505.04953](https://arxiv.org/abs/2505.04953)
- **Zipping Segment Trees**, Barth & Wagner, SEA 2020, arXiv 2004.03206. Dynamic segment trees built on zip trees, compared with rotation-based trees. In memory. — [S2 citations](https://api.semanticscholar.org/graph/v1/paper/arXiv:1806.06726/citations)
- **To Zip Through the Cost Analysis of Probabilistic Programs**, 2025, arXiv 2508.14249. A Liquid Haskell probability monad, described as the first formal verification of zip-tree expected runtime, with slightly improved bounds. — [arXiv 2508.14249](https://arxiv.org/pdf/2508.14249)
- **The Functional Essence of Imperative Binary Search Trees**, PACMPL / PLDI 2024, doi:10.1145/3656398. Functional move-to-root, splay, and zip-tree algorithms, mechanized in Coq/Iris. — [S2](https://api.semanticscholar.org/graph/v1/paper/arXiv:1806.06726/citations)
- **A Functional Correspondence between Top-down and Bottom-up Tree Algorithms**. Year and venue not retrieved. — [S2](https://api.semanticscholar.org/graph/v1/paper/arXiv:1806.06726/citations)
- **Joinable Parallel Balanced Binary Trees**, Blelloch et al., ACM TOPC 2022, doi:10.1145/3512769. Join-based parallel BSTs. Zip trees are cited, not implemented. Parallel, in memory. — [S2](https://api.semanticscholar.org/graph/v1/paper/arXiv:1806.06726/citations)
- **Fast and Theoretically Efficient Batch-Parallel Link-Cut Trees, Euler Tour Trees, and Treaps (MOJOS)**, SPAA 2026, arXiv 2609.14746. Treap-based batch-parallel dynamic trees. It cites both papers, plausibly for the link-cut application of biased zip-zip trees (inference). In memory. — [S2](https://api.semanticscholar.org/graph/v1/paper/arXiv:2307.07660/citations)
- **Probabilistic Skipping-Based Data Structures with Robust Efficiency Guarantees**, 2025, doi:10.1145/3719027.3765149 (S2 also lists IACR ePrint, a venue conflict). Adaptive attacks on skip lists and treaps, plus robust variants. — [S2](https://api.semanticscholar.org/graph/v1/paper/arXiv:2307.07660/citations)
- **Privacy-Preserving Learning-Augmented Data Structures**, 2025, arXiv 2510.00165. A strongly history-independent learning-augmented structure. It cites zip-zip trees for history independence and biasing. — [S2](https://api.semanticscholar.org/graph/v1/paper/arXiv:2307.07660/citations)
- **Pure Binary Finger Search Trees**, SOSA 2025, doi:10.1137/1.9781611978315.14. BSTs storing only a value and parent/child pointers, with O(lg d) finger search. Cites zip-zip trees. — [SIAM](https://epubs.siam.org/doi/epdf/10.1137/1.9781611978315.14)
- **Range-Based Set Reconciliation Without Homomorphic Hashing**. Cites both papers per S2. Authors, year, and venue could not be retrieved (S2 search returned 429), and web search found no copy. — [S2](https://api.semanticscholar.org/graph/v1/paper/arXiv:2307.07660/citations)
- **Scaling Up Transactions with Slower Clocks (DCTL)**, PPoPP 2024, doi:10.1145/3627535.3638472. Concurrency control and STM, with a DBMS built on it. S2 lists it as citing Zip Trees. From the abstract, zip trees are at most a cited benchmark or background structure. Whether DCTL's evaluation uses a zip tree is unverified. — [S2](https://api.semanticscholar.org/graph/v1/paper/arXiv:1806.06726/citations)
- **Efficient Access History for Race Detection** (SPAA 2021, doi:10.1145/3409964.3461825) and **PINT: Parallel INTerval-Based Race Detector** (IPDPS 2022, doi:10.1109/ipdps53621.2022.00087). Interval access-history trees for race detection, which plausibly use treap or zip-style trees (inference, unverified). In memory. — [S2](https://api.semanticscholar.org/graph/v1/paper/arXiv:1806.06726/citations)
- Others citing only in passing: *A Foundation for Proving Splay is Dynamically Optimal* (arXiv 1907.06310); *M-PBBST(n1,n2)* (Research Square 2023); *Shuffle Tree* (Research Square 2023); *Scheduling Algorithms for the Smart Grid* (KIT PhD thesis 2020, doi:10.5445/IR/1000122593). — [S2](https://api.semanticscholar.org/graph/v1/paper/arXiv:1806.06726/citations)

### Inferences
- No citing work found applies zip or zip-zip trees to disk, external memory, blocking, caches, DRAM/SSD tiers, or a DBMS storage layer. DCTL is a DBMS and concurrency paper but cites zip trees only as a related BST, as far as the abstract shows.
- Goodrich's UC Irvine group (Gila, Goodrich, Eppstein, Kitagawa) is the active line extending zip trees. Its closest step toward external memory is the string B-tree in Zip-Tries.

### Gaps
- Google Scholar "cited by" could not be queried, so it may list additional theses or course projects.
- Full texts of DCTL, PINT, and Range-Based Set Reconciliation Without Homomorphic Hashing were not checked for how zip trees are used.

## Q3. Are there concurrent, parallel, or persistent-memory zip trees?

### Takeaway
There is **lock-based** concurrent work only: Timmel's 2017 senior thesis and Caleb Levy's 2018 GitHub repo. No published **non-blocking or lock-free** zip tree was found, and the 2023/2024 zip-zip paper says "there remains no known non-blocking implementation." Parallel work exists only for zip-tries (Goodrich group) and for related join-based parallel trees. No persistent-memory (NVM/PMEM) zip tree was found.

### Cited Findings
- Timmel 2017 Princeton senior thesis: a preliminary lock-based concurrent zip tree. — [arXiv 1806.06726v4](https://arxiv.org/pdf/1806.06726v4)
- caleblevy/ziptrees on GitHub, "Implementations of (concurrent) Zip Trees" in Python, C, and C++. It was created and last pushed on 14 Nov 2018 and has 3 stars. The concurrency code was not inspected in detail. — [GitHub](https://github.com/caleblevy/ziptrees)
- The zip-zip paper's future work says zip trees "present themselves well to concurrent implementations, and there remains no known non-blocking implementation." — [arXiv 2307.07660v2](https://arxiv.org/pdf/2307.07660v2)
- Parallel zip-tries with O(log n) span, and a parallel string B-tree in the PEM model. — [arXiv 2505.04953](https://arxiv.org/abs/2505.04953)
- An HN discussion of zip trees notes that a lock-free version would be harder than a lock-based one. — [Hacker News](https://news.ycombinator.com/item?id=18291651)
- Web searches for "concurrent zip tree lock-free" and for "zip tree" with persistent memory, lock-based, or thesis turned up only the original paper. The nearest lock-free balanced-tree work, e.g., [arXiv 2601.05225](https://arxiv.org/pdf/2601.05225), is not zip-tree-based. — [search results incl. arXiv 1806.06726](https://arxiv.org/pdf/1806.06726)

### Inferences
- A non-blocking zip or zip-zip tree is still an explicitly stated open problem from the authors, as of the 2024 arXiv v2.

### Gaps
- Whether the Algorithmica version or any 2025–2026 preprint resolved non-blocking zip trees could not be confirmed beyond the S2 citation lists, which show none.

## Q4. GitHub and industry implementations (databases, KV stores, file systems)

### Takeaway
There are dozens of small or teaching implementations and one significant production use. **open62541** (an OPC UA stack) uses an intrusive C zip tree throughout, entirely in memory, including an in-memory nodestore. There is one experimental **zip tree layered on a persistent KV store**: AljoschaMeyer/kv_3d_storage (Rust, 2024, incomplete). No zip-zip tree implementation in a database, KV store, or file system was found.

### Cited Findings
- **open62541** `deps/ziptree.h`: a "Reusable zip tree implementation" by Julius Pfrommer (2018, 2021–2022), MPL-2.0. It allows duplicate keys, and "The pointer-value of the elements are used as the rank." — [GitHub](https://github.com/open62541/open62541/blob/master/deps/ziptree.h)
- In open62541, `gh search code ZIP_HEAD` shows use in `plugins/ua_nodestore_ziptree.c` (the in-memory nodestore), timers (`arch/common/timer.h`), event-loop FD trees (POSIX, lwIP, Zephyr, IOCP), subscriptions and monitored items, reference trees, async operations, PubSub, the nodeset loader, and file-transfer driver indices. All of these are in-memory. — [GitHub open62541](https://github.com/open62541/open62541)
- **AljoschaMeyer/kv_3d_storage**: "A 3d-ish-zip-tree on top of a persistent kv store." The README says "Mostly experimental for now, but will hopefully power storage in willow-rs." It was created 29 Jun 2024, last pushed 6 Jul 2024, and has 4 commits. Its module doc maps each zip-tree vertex to one KV entry. The key is the rank, encoded as one byte, concatenated with the point encoded in xyz, yzx, or zxy order depending on `r % 3`. The value holds the rank, the value, a monoidal summary, and the left and right child ranks. Children are found with `find_lte`/`find_gte` range queries on the ordered KV backend. Insert, delete, and flush are commented out in the `BackEnd` trait. — [GitHub](https://github.com/AljoschaMeyer/kv_3d_storage)
- willow-rs actually ships a sled-backed store described as using a plain design, "without the use of fancy data structures." No evidence was found that kv_3d_storage was adopted. — [docs.rs willow_store_simple_sled](https://docs.rs/willow-store-simple-sled); [Willow 3d storage page](https://willowprotocol.org/more/3dstorage/index.html), which does not mention zip trees.
- Other implementations, all in-memory and not database-integrated:
  - dominikkempa/zip-tree (C++, the implementation credited in the paper) — [GitHub](https://github.com/dominikkempa/zip-tree)
  - jerry73204/ziptree-rs (Rust) — [GitHub](https://github.com/jerry73204/ziptree-rs)
  - ofekih/ZipTree (C++, by Ofek Gila, the zip-zip co-author) — [GitHub search](https://github.com/ofekih/ZipTree)
  - yihuang/ziptree (Go, Jan 2026, no README) — [GitHub](https://github.com/yihuang/ziptree)
  - huesflash/ziptree ("indices instead of pointers and iterative operations")
  - JamesErrington/zig-ziptree (Zig)
  - VitorTrin/ziptree (Elixir NIF)
  - codehound42, Ashwin-op, haietza, MarkLehecka (C), plus many course projects (e.g., UCI CS 261P) — [GitHub](https://github.com/codehound42/Zip-Tree-Implementation), [GitHub](https://github.com/Ashwin-op/zip-tree), [GitHub](https://github.com/haietza/zip-trees)
- GitHub searches for "zip-zip" and "zipzip" returned only unrelated repos. No zip-zip tree implementation was found by name. — (`gh search repos`, Dec 2026)
- Web searches for "zip tree" with database, storage engine, key-value store, or disk returned only LSM and B+-tree material. None of it uses zip trees. — [search incl. ForestDB](http://csl.snu.ac.kr/papers/tc16.pdf)

### Inferences
- kv_3d_storage is the only artifact found that puts a zip tree on durable storage. Its layout stores one vertex per KV entry with a rank-prefixed key, which is effectively a skip list by level inside an LSM or B-tree. That is the opposite of blocking: it relies on the KV engine's own pages for I/O locality and does not pack rank bands into nodes.
- open62541's rule of using the pointer value as the rank is a notable engineering variant. It is deterministic per allocation and not geometric. Inference: it likely relies on the number of trailing zero bits or a hash of the pointer, but the macro body was not inspected.

### Gaps
- The concurrency code in caleblevy/ziptrees was not examined.
- yihuang/ziptree is plausibly blockchain or Cosmos-related given the author, but that is unverified.
- GitHub code search for zip-zip rank-pair code (e.g., "r2" with "geometric") was not exhaustive.

## Q5. Has anyone blocked a zip tree into multi-key nodes (a "B-zip tree") or analyzed zip trees in the external-memory (DAM) model?

### Takeaway
No evidence was found of a blocked or B-ary zip tree, a "B-zip tree," or a DAM, cache-oblivious, or cache-conscious analysis of zip or zip-zip trees. The closest prior art blocks the **isomorphic structures**: B-skip-lists, B-treaps, and skip B-trees (cited below), plus the external-memory string B-tree in Zip-Tries. None of these is built on zip-tree ranks or the zip/unzip operations.

### Cited Findings
- Both founding papers contain no external-memory, B-tree, or blocking content (full-text grep). — [arXiv 1806.06726v4](https://arxiv.org/pdf/1806.06726v4); [arXiv 2307.07660v2](https://arxiv.org/pdf/2307.07660v2)
- Zip-Tries' external-memory work is a parallel string B-tree in PEM, an existing structure. The zip-trie itself is a binary, pointer-based structure. — [arXiv 2505.04953](https://arxiv.org/abs/2505.04953)
- Zip-Tries notes that skip lists hold about two copies of each node on average, while zip trees hold one. — [arXiv 2505.04953v1 HTML](https://arxiv.org/html/2505.04953v1)
- **B-skip-list** (Golovin): uniquely represented, promotes with probability about 1/B, depth O(log_B n). — [arXiv 1005.0662](https://arxiv.org/pdf/1005.0662)
- **B-treaps** (Golovin): a uniquely represented alternative to B-trees. — [ResearchGate](https://www.researchgate.net/publication/220897013_B-Treaps_A_Uniquely_Represented_Alternative_to_B-Trees)
- **Skip B-Trees**. — [ResearchGate](https://www.researchgate.net/publication/221039116_Skip_B-Trees)
- **Write-optimized skip lists**: range queries in O(log_{B^ε} N + K/B) I/Os w.h.p. — [OSTI](https://www.osti.gov/servlets/purl/1465492)
- **History-Independent Dynamic Partitioning with Applications to B-Trees, Skip Lists and Fusion Trees** (ACM). — [ACM DL](https://dl.acm.org/doi/10.1145/3810240); [NSF PAR](https://par.nsf.gov/servlets/purl/10654894)
- Searches for "zip tree external memory B-tree blocked nodes" and for "zip tree" with database, disk, or KV store found no zip-tree-specific blocked or external-memory structure. — [search results](https://arxiv.org/html/2505.04953v1)

### Inferences
- Because zip trees are isomorphic to skip lists, a "B-zip tree" that groups rank bands (e.g., ⌊rank / log B⌋) into blocks is a close relative of the B-skip-list, B-treap, and unique-representation line (Golovin), not something new in principle. Novelty would have to come from zip-specific features: O(log log n)-bit ranks, the biased log-weight rank rule driving DRAM/SSD tier placement, JIT tie-breaking, zip/unzip-based block splits, or strong history independence carried to disk. As far as I found, none of these has been done for zip-zip trees.
- Background knowledge, not verified in this session: Merkle Search Trees (Auvolat and Taïani, 2019) and "prolly trees" (Dolt/Noms) derive node levels from key hashes geometrically and pack them into B-tree-like nodes on content-addressed storage. They are the de facto industrial instance of a blocked skip list / zip tree, although they do not cite zip trees as far as I know. They should be checked as prior art before any novelty claim.

### Gaps
- Searches could not reach Google Scholar or DBLP (bot-blocked), so a thesis or workshop paper on a blocked or cache-aware zip tree could exist undetected.
- History-Independent Dynamic Partitioning was not read to see whether it cites zip trees.
- The Merkle Search Tree / prolly-tree connection is from memory and needs verification.
