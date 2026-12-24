# Concurrency Control for a Weight-Biased (Learned) Zip-Zip Tree: Techniques, Competitors, and a Recommended Design

Scope: concurrency for randomized heap-ordered search trees (treaps, zip/zip-zip trees, skip lists), optimistic index synchronization (OLC, LeanStore-style latches, version validation, EBR, hazard pointers, RCU), concurrent self-adjusting trees (CBTree, splay-list, 2026 concurrent splay-based tree), and how to make rare reranks and demotion sweeps safe alongside lock-free reads. Written December 2026.

Source-verification note: claims marked "(not re-fetched this session)" come from well-known primary papers whose URLs are given, but the text was not re-read during this research pass. Treat their numbers as needing a check before final citation. Two full-text PDFs (artsync.pdf and the splay-list PDF) could not be text-extracted here. Splay-list numbers come from the ar5iv HTML rendering instead.

---

## Q1. Optimistic synchronization primitives: OLC, LeanStore latches, version-validated reads, EBR, hazard pointers, RCU

### Takeaway
Version-validated optimistic reads have become the standard for read-mostly in-memory indexes. This means Optimistic Lock Coupling (OLC), in which readers write no shared memory and writers take a per-node lock and bump a version. OLC scales close to lock-free designs and is far simpler to implement. Every such scheme needs deferred memory reclamation. Epoch-based reclamation (EBR/DEBRA) is the cheapest option, at about 10% average overhead in Brown's measurements. Hazard pointers are more robust, but they add a store and fence per node visited.

### Cited Findings
- Leis, Scheibner, Kemper, Neumann (DaMoN 2016), "The ART of Practical Synchronization", synchronize the Adaptive Radix Tree with two protocols: Optimistic Lock Coupling and ROWEX (Read-Optimized Write EXclusion). The authors report that "both perform and scale very well while being much easier to implement than lock-free techniques." — [Leis et al. DaMoN 2016](https://db.in.tum.de/~leis/papers/artsync.pdf); [GT course copy](https://faculty.cc.gatech.edu/~jarulraj/courses/4420-s19/papers/09-oltpindexes2/leis-damon2016.pdf)
- The same paper says traditional (pessimistic) lock coupling "performs very badly on modern multi-core CPUs even if the locks do not logically conflict." Every reader writes to the lock word of every node on the path, so the root's cache line bounces between cores. — [Leis et al. 2016](https://db.in.tum.de/~leis/papers/artsync.pdf)
- OLC can be applied to most data structures without changing their node layout. ROWEX gives similar scalability but requires changes to the data structure. Both need no special hardware, whereas HTM was one of the compared alternatives. — [TUM lecture slides on synchronization](https://db.cit.tum.de/teaching/ss17/transactions/pdf/synchronization.pdf?lang=en)
- OLC mechanics, from the paper (not re-fetched this session). Each node has a lock word that combines a lock bit, an obsolete bit, and a version. A reader does `v = readLockOrRestart(node)`, reads fields, and calls `checkOrRestart(node, v)` before it dereferences a child pointer or uses a read value. A writer does `upgradeToWriteLockOrRestart(node, v)` with a CAS, and unlocking increments the version. Readers do no shared writes. — [Leis et al. 2016](https://db.in.tum.de/~leis/papers/artsync.pdf)
- An independent CMU student implementation of ART found that OLC "scales better than the fine-grained lock coupling and the coarse-grained lock approach." — [CART poster](https://yliang412.github.io/cart/files/poster.pdf)
- LeanStore uses an optimistic lock per page. Inner-node traversal and leaf point lookups in the B-tree run in optimistic mode, so reads take no latches. An exclusive mode serves modifications, and a shared mode serves long scans. — [LeanStore project page](https://www.cs.cit.tum.de/dis/research/leanstore)
- Böttcher, Leis, Giceva, Neumann, Kemper (DaMoN 2020), "Scalable and Robust Latches for Database Systems", designed a hybrid latch for Umbra. It combines optimistic, shared, and exclusive modes and uses a lightweight parking lot to handle contention. — [Böttcher et al. 2020](https://db.cit.tum.de/~boettcher/locking.pdf?lang=de); [FAU record](https://cris.fau.de/publications/255101484)
- In a common hybrid-latch encoding, a writer makes the version odd on acquire and even on release. An optimistic reader validates that the version is unchanged and even. (This is a secondhand description from a Rust implementation modeled on LeanStore, not from the paper itself.) — [ferntree latch.rs](https://docs.rs/crate/ferntree/0.2.0/source/src/latch.rs)
- Alhomssi and Leis (CIDR 2021) note that OLC "was advocated in previous work to synchronize B-Trees." They also discuss hybrid latches that pair optimistic scalability with OS-mutex robustness. — [CIDR 2021 paper](https://www.vldb.org/cidrdb/papers/2021/cidr2021_paper21.pdf)
- Hart, McKenney, Demke Brown, Walpole (JPDC 2007), "Performance of memory reclamation for lockless synchronization", compared quiescent-state-based reclamation (QSBR, the RCU style), epoch-based reclamation, and hazard pointers. They found "no globally optimal scheme." Data structure, workload, and environment all change the ranking. A shorter version won the IPDPS 2006 best paper award. — [dblp JPDC 2007](https://dblp.org/rec/journals/jpdc/HartMBW07); [IPDPS 2006 PDF](https://www.read.seas.harvard.edu/~kohler/class/aosref/hart06making.pdf)
- Hart's thesis reports that memory reclamation can be a dominant cost in lock-free algorithms. It also says the reclamation scheme can be chosen mostly independently of the algorithm. — [Hart MSc thesis](https://www.cs.toronto.edu/~tomhart/masters_thesis.html)
- Brown's DEBRA (Distributed Epoch-Based Reclamation, PODC 2015; extended arXiv 1712.01044) uses per-thread limbo bags. Experiments on a balanced BST show "on average 10%, and at worst 28%" overhead. A thread can block reclamation only while it is inside a data-structure operation. A thread that stalls mid-operation still blocks reclamation, which motivated DEBRA+. — [Brown, arXiv 1712.01044](https://arxiv.org/pdf/1712.01044); [DEBRA full paper](https://www.cs.utoronto.ca/%7Etabrown/debra/fullpaper.pdf)
- Kim, Brown, Singh (2024), "Are Your Epochs Too Epic? Batch Free Can Be Harmful": EBR schemes such as DEBRA free objects in large batches. This defeats a key jemalloc optimization, and the authors find the allocator interaction can dominate performance. — [arXiv 2401.11347](https://arxiv.org/html/2401.11347v1)

### Inferences
- The project's measured 7.3x read scaling on 8 threads with static weights and no locks is roughly the ceiling for this design. Any synchronization must keep readers free of shared writes. Concretely, there should be no reader-side lock acquisition, no reader refcount, and no per-lookup shared counter increment. OLC/seqlock validation and RCU/EBR meet this requirement. Reader-writer locks and pessimistic lock coupling do not.
- EBR (or QSBR, if the engine has natural quiescent points such as the end of each query) is the right reclamation choice for a C11 engine of this size. Hazard pointers would put a store plus a `seq_cst` fence on every node of every lookup. That cost is exactly what the project measured as harmful when a counter is written on every lookup.
- In C11, optimistic reads must use `atomic_load_explicit(..., memory_order_acquire)` (or relaxed loads plus an acquire fence before the version re-check) for every field read under speculation. Plain loads of fields a writer may be changing are a data race, and therefore undefined behavior.

### Gaps
- The text of artsync.pdf could not be extracted in this session, so exact Mops/s figures for OLC vs. ROWEX vs. HTM vs. Masstree on ART are not given here. They are in Figure "scalability" of the paper.
- No direct head-to-head measurement of EBR vs. hazard pointers on a treap or zip tree was found.

---

## Q2. Concurrent randomized trees and skip lists, concurrent BSTs, and the Bw-tree. Is there a concurrent zip tree paper?

### Takeaway
No peer-reviewed concurrent or non-blocking zip-tree or zip-zip-tree algorithm exists as of December 2026. The zip-zip paper states that "there remains no known non-blocking implementation." The only direct artifact is an unpublished lock-based senior-thesis implementation. The closest proven designs fall into two families. The first is lock-free and lazy skip lists, which zip trees are isomorphic to. The second is optimistic or version-validated BSTs: Bronson's AVL tree, Natarajan-Mittal, Ellen et al., and RCU-based Citrus and Bonsai.

### Cited Findings
- Tarjan, Levy, Timmel (Zip Trees, WADS 2019 / ACM TALG 2021) argue that zip trees' simplicity makes them "especially amenable to concurrent operations." An earlier version says the third author built a preliminary lock-based concurrent zip tree in his senior thesis. — [Zip Trees arXiv 1806.06726](https://arxiv.org/pdf/1806.06726); [v2](https://arxiv.org/abs/1806.06726v2)
- Gila, Goodrich, Tarjan (WADS 2023), on zip-zip trees: the introduction says they "would similarly work well in a concurrent setting, since most updates affect only the bottom of the tree," but adds that this is "not explored in this paper." The future-work section states that "there remains no known non-blocking implementation" of zip trees and their variants. — [Gila, Goodrich, Tarjan, arXiv 2307.07660](https://ar5iv.labs.arxiv.org/html/2307.07660)
- A 2026 arXiv paper on batch-parallel link-cut trees, Euler-tour trees, and treaps says its batch-parallel algorithms extend to zip trees with minimal modification. This is batch-parallel (bulk-synchronous), not concurrent per-operation. — [arXiv 2609.14746](https://arxiv.org/pdf/2609.14746)
- Zip-tries (2025) give parallel search and update with O(log n) span on strings. They are related to zip trees but are not a concurrent zip tree. — [arXiv 2505.04953](https://arxiv.org/pdf/2505.04953)
- Bronson, Casper, Chafi, Olukotun (PPoPP 2010), "A Practical Concurrent Binary Search Tree": a relaxed-balance AVL tree with hand-over-hand optimistic validation. Each node has a version number. Rotations "shrink" or "grow" a node by changing its version, so readers re-validate. Validation "minimizes spurious retries when concurrent structural changes cannot affect the correctness of the search." Deletes may leave routing nodes. A lazy copy-on-write variant supports a linearizable clone. A secondary summary reports 39% higher single-threaded and 32% higher multi-threaded throughput than a tuned concurrent skip list (not verified against the paper's own tables). — [Bronson et al. academia.edu copy](https://www.academia.edu/1307903/A_practical_concurrent_binary_search_tree)
- Natarajan and Mittal (PPoPP 2014), "Fast Concurrent Lock-Free Binary Search Trees": an external BST that marks edges rather than nodes. It outperforms other concurrent BSTs "by as much as 100%," especially under high contention. — [Natarajan and Mittal 2014](https://dx.doi.org/10.1145/2555243.2555256)
- Ramachandran and Mittal (ICDCN 2015), a lock-free internal BST: up to 35% improvement over the next best algorithm. — [ACM DOI](https://unpaywall.org/10.1145%2F2684464.2684472)
- Ellen, Fatourou, Ruppert, van Breugel (PODC 2010), "Non-blocking Binary Search Trees": the first practical lock-free external BST, using per-node info records ("flags") and helping (not re-fetched this session). — [ACM DOI 10.1145/1835698.1835736](https://doi.org/10.1145/1835698.1835736)
- Lock-free skip lists: Fraser's PhD thesis ("Practical lock-freedom", Cambridge 2004) gives a CAS-based lock-free skip list with epoch reclamation. Herlihy, Lev, Luchangco, Shavit (SIROCCO 2007), "A Simple Optimistic Skiplist Algorithm" (the lazy skip list), uses per-node locks for updates and wait-free `contains`. Herlihy-Shavit's textbook *The Art of Multiprocessor Programming* gives the lock-free variant (not re-fetched this session). — [Fraser thesis](https://www.cl.cam.ac.uk/techreports/UCAM-CL-TR-579.pdf); [Herlihy et al. 2007](https://doi.org/10.1007/978-3-540-72951-8_11)
- RCU-style BSTs with wait-free reads: Arbel and Attiya (PODC 2014), "Concurrent Updates with RCU: Search Tree as an Example" (Citrus). Writers use fine-grained locks and `synchronize_rcu` when deleting a node with two children, and readers run inside RCU read-side sections with no locks or retries. Clements, Kaashoek, Zeldovich (ASPLOS 2012), "Scalable Address Spaces Using RCU Balanced Trees" (Bonsai). A single writer at a time builds new versions by path-copying a balanced tree, and lock-free readers see a consistent snapshot after one atomic root-pointer swap. — not re-fetched this session: [Citrus DOI](https://doi.org/10.1145/2611462.2611471); [Bonsai PDF](https://pdos.csail.mit.edu/papers/rcuvm:asplos12.pdf)
- Bw-tree (Levandoski, Lomet, Sengupta, ICDE 2013): a latch-free B-tree built on a mapping table with CAS-installed delta records. Wang et al. (SIGMOD 2018), "Building a Bw-Tree Takes More Than Just Buzz Words", built OpenBw-Tree and found it slower than OLC-synchronized B+trees, ART, and Masstree on in-memory workloads, with lock-freedom bringing no throughput win (not re-fetched this session). — [Wang et al. SIGMOD 2018](https://www.cs.cmu.edu/~huanche1/publications/open_bwtree.pdf)
- DeltaTree (2013), a locality-aware concurrent search tree, is another optimistic-validation BST that cites Bronson's validation as "somewhat similar." — [DeltaTree arXiv 1312.2628](https://arxiv.org/pdf/1312.2628)

### Inferences
- **Zip/unzip and concurrent readers.** These operations are not single-pointer atomic changes, which is the main hazard for in-place concurrency on this tree. Unzip (insert) splits a path into two spines below the new node, and zip (delete) merges two spines. A reader that descends mid-operation can follow a pointer that the writer has already redirected. The reader can then land in the wrong spine and report a false "absent", even though no node was freed. Bronson-style per-node versions catch this only if every node whose child pointer changes has its version bumped before the change and after it. A reader must then validate each parent's version after reading the child pointer, hand-over-hand.
- **Skip-list correspondence.** Zip trees are isomorphic to skip lists (ranks equal levels). So the splay-list's synchronization (lock-free searches, hand-over-hand locked updates) is the closest existing evidence that a rank-adjusting, rank-ordered structure can have lock-free reads with locked restructuring.
- **Path-copying (Bonsai) fits zip-zip trees unusually well.** An insert or delete changes pointers only on the root-to-node path and the two zipped spines. Gila et al. bound total pointer changes by about 12n w.h.p., which is why partial persistence costs O(n) space. Path-copying copies those changed nodes plus their ancestors (O(depth) copies per update).

### Gaps
- The senior-thesis lock-based concurrent zip tree (Timmel) could not be located, so its design and numbers are unknown.
- No published throughput numbers exist for any concurrent treap or zip tree against Bronson, Natarajan-Mittal, or skip lists.

---

## Q3. Concurrent self-adjusting trees (CBTree, splay-list, 2026 concurrent splay-based tree): design and throughput vs. non-adjusting trees

### Takeaway
Every practical concurrent self-adjusting design avoids splay-on-every-access. They restructure rarely and probabilistically, which is the same idea as the project's power-of-two rerank trigger. Splay-list measurements show a sampling probability of about 1/100 to be the sweet spot. With p = 1 (exact counting on every op), the splay-list is 15-40% slower than a plain skip list. With p = 1/100, it is 1.12-2.0x faster on skewed workloads. CBTree has shorter paths but degrades under high skew and concurrency.

### Cited Findings
- **CBTree** (Afek, Kaplan, Korenfeld, Morrison, Tarjan; DISC 2012, journal version *Distributed Computing* 27(6):393-417, 2014): a counting-based BST in which frequently accessed items move toward the root. Rotations happen at an amortized subconstant o(1) rate per operation when m >> n. An access to v traverses O(log(m/c)) nodes, where c is v's access count. The authors note that sequential self-adjusting trees "do not lend themselves to an efficient concurrent implementation." CBTree scales because rotations are rare. On skewed real-workload traces it beat existing concurrent trees. — [CBTree, Princeton record](https://collaborate.princeton.edu/en/publications/cbtree-a-practical-concurrent-self-adjusting-search-tree/); [journal DOI](https://link.springer.com/doi/10.1007/s00446-014-0229-0)
- **Splay-list** (Aksenov, Alistarh, Drozdova, Mohtashami; DISC 2020, LIPIcs vol. 179, paper 3; later in *Distributed Computing*). Design: a skip list in which each element's height adapts to its access rate. Each key has a hit counter, incremented by contains, insert, and delete.
  - A key is promoted ("ascent") when its subtree's hits exceed m/2^(k−h−1), and demoted ("descent") when the merged subtrees fall to m/2^(k−h) or below.
  - Height grows as log m via lazy expansion.
  - Deletes are logical. The list is rebuilt once deleted-key hits reach half of all hits, at O(M) time and O(n log M) memory.
  - Bounds: amortized O(log(m/hits_u)) for hit operations, which is static optimality matching CBTree. With probability-1/c relaxed updating, the bound is expected O(c·log(m/hits_u)), the first such guarantee under approximate counters.
  - — [Splay-list ar5iv](https://ar5iv.labs.arxiv.org/html/2008.01009); [arXiv 2008.01009](https://arxiv.org/abs/2008.01009); [Dagstuhl DOI](https://drops.dagstuhl.de/entities/document/10.4230/LIPIcs.DISC.2020.3)
- Splay-list concurrency: searches are lock-free. Updates and rebalancing take locks hand-over-hand on the forward pass, and the structure is claimed linearizable (Theorem 10). The pseudocode does a global fetch-and-add on the operation counter m and locks the head node. The paper says sampling (probability p) matters because exact counting forces every search to write. — [Splay-list ar5iv](https://ar5iv.labs.arxiv.org/html/2008.01009)
- Splay-list sequential results, normalized to a plain skip list. The baseline ran at 2.87M, 2.84M, and 3.56M ops/s on 90-10, 95-5, and 99-1 workloads. Average path lengths at p=1/100 were 23.1/21.7/17.3 for the splay-list vs. 9.4/8.9/7.5 for CBTree vs. about 31 for the skip list. — [Splay-list ar5iv](https://ar5iv.labs.arxiv.org/html/2008.01009)

  | Workload | Splay-list p=1 | p=1/10 | p=1/100 | p=1/1000 | CBTree p=1/100 |
  |---|---|---|---|---|---|
  | 90-10 | 0.60x | 1.10x | 1.12x | 1.02x | 1.71x |
  | 95-5 | 0.69x | 1.34x | 1.39x | 1.17x | 2.09x |
  | 99-1 | 0.85x | 1.89x | 2.01x | 1.64x | 2.36x |

- Splay-list concurrent results on a 4-socket Xeon Gold 6150 (72 hardware threads), 10 s runs. Exact numbers appear only in the figures. The text reports that the splay-list scales well across update rates and workloads. CBTree (fair and unfair variants) "scales well only for moderate skew and low update rates" and degrades under high skew. CBTree wins on uniform workloads, and the splay-list matches or beats all others on Zipf(1). Longer runs help adaptation: at p=1/100, 10-minute runs are 12-30% faster than 10-second runs (99-1: 6.71M to 8.18M ops/s). Read-write overhead is at most 15% (99-1), 7% (95-5), and 5% (90-x). — [Splay-list ar5iv](https://ar5iv.labs.arxiv.org/html/2008.01009)
- **Concurrent Splay-Based Tree** (Aksenov, van Bevern, Shilkin; arXiv 2606.28889, June 2026):
  - Built on Bronson et al.'s concurrent AVL tree.
  - A node rotates only if its depth exceeds B·log(m/ac(x)), and then only with probability PTHRESHOLD. Rotation (zig-zig/zig-zag, each step reducing depth by 2) stops once depth is at most A·log(m/ac(x)).
  - Parameters: splay probability 1/(20T) for T threads, B = 2.5, A = 0.7.
  - Two counter variants: an exact 64-bit per-node counter with fetch-and-add, and a 6-bit Morris approximate counter that increments its exponent r with probability 1/2^r.
  - Setup: Java, OpenJDK 21, 64 cores, 10^6 keys.
  - Read-only results: the plain AVL tree is best on uniform, 90/10, and Zipf; the splay variants match or beat it on 95/5 and 99/1. CBTree underperformed the authors' expectations.
  - Update-heavy results (80/10/10): the splay variants beat AVL on almost all workloads but are slightly worse on uniform. The approximate-counter variant is slightly faster than the exact one.
  - Exact numbers are only in the figures. — [arXiv 2606.28889](https://arxiv.org/html/2606.28889)

### Inferences
- **Self-adjustment does not reliably beat a good static concurrent tree.** Across CBTree, the splay-list, and the 2026 splay-based tree, it pays off only at high skew (roughly 95/5 and above). On uniform or mild skew, the non-adjusting baseline (AVL, CBTree-on-uniform, skip list) wins. The project should expect the same from its learned mode and should report it honestly.
- **Write frequency is the dominant cost.** The splay-list at p=1, with counter writes and checks on every op, is 15-40% slower than the plain skip list even single-threaded. Multi-threaded, the gap is worse because the hot keys' counters become contended cache lines. This matches the project's own observation that the learned mode writes a counter on every lookup.
- **Morris counters fit the project's trigger exactly.** The project restructures when a key's frequency crosses a power of two. A Morris counter stores r ≈ log2(count) and increments with probability 2^−r, so each increment is a power-of-two crossing. The counter write and the rerank decision become the same rare event, with expected writes per key of O(log count) instead of O(count). This is the 6-bit counter of Aksenov et al. 2026.

### Gaps
- Absolute concurrent Mops/s for splay-list, CBTree, and the 2026 splay-based tree are only in figures that could not be extracted.
- No paper compares a concurrent self-adjusting tree against a concurrent biased (weight-ranked) treap or zip tree.

---

## Q4. Making occasional restructuring (rerank, demotion sweep) safe: path-copying/persistence, copy-on-write, background/batched restructuring, RCU

### Takeaway
For a tree whose writes are rare relative to reads, a single-writer, path-copying design gives wait-free readers that never retry. Readers dereference an atomic root and never see a half-done zip or unzip. Memory is freed via EBR/QSBR. Zip-zip trees suit this because updates touch few pointers (≤ ~12n total pointer changes w.h.p. over n updates, which yields O(n)-space partial persistence). Path-copying adds O(depth) node copies per update. Bonsai trees and the Bronson tree's lazy copy-on-write clone both apply the same principle to balanced BSTs.

### Cited Findings
- Gila et al. make zip-zip trees partially persistent using Driscoll-Sarnak-Sleator-Tarjan fat-node / node-splitting. The key bound: over n updates, "the number of data or pointer changes in T is at most N = 12n with (very) high probability," giving O(n) space. — [Gila et al. ar5iv 2307.07660](https://ar5iv.labs.arxiv.org/html/2307.07660)
- Biased zip-zip trees set r1 = ⌊log w_k⌋ + X_k (X_k geometric with p = 1/2), and r2 is uniform over [1, ⌈log^c n⌉], c ≥ 3. Expected depth is O(log(W/w_k)), via duality with biased skip lists. A weight change is simulated "by deleting and reinserting a key with its new weight." — [Gila et al. ar5iv 2307.07660](https://ar5iv.labs.arxiv.org/html/2307.07660)
- Bonsai (Clements et al., ASPLOS 2012) is the reference design for RCU + path-copying balanced trees. Writers, serialized by a lock, build new nodes for the modified path. Readers run lock-free under RCU and see a consistent snapshot published by one atomic pointer store, and old nodes are freed after a grace period (not re-fetched this session). — [Bonsai PDF](https://pdos.csail.mit.edu/papers/rcuvm:asplos12.pdf)
- Bronson et al.'s lazy copy-on-write produces a linearizable clone of the tree for consistent iteration, showing that COW can coexist with optimistic in-place updates. — [Bronson et al.](https://www.academia.edu/1307903/A_practical_concurrent_binary_search_tree)
- Citrus (Arbel and Attiya, PODC 2014) uses RCU so readers run wait-free while writers lock locally. It is an example of in-place updates (not path-copying) made safe by RCU's grace-period wait before reusing or unlinking (not re-fetched this session). — [Citrus DOI](https://doi.org/10.1145/2611462.2611471)
- The splay-list makes restructuring rare via probability-p sampling. It handles heavy reorganization (removing logically deleted keys) as an occasional full rebuild when deleted hits reach half of all hits. — [Splay-list ar5iv](https://ar5iv.labs.arxiv.org/html/2008.01009)
- The 2026 concurrent splay-based tree scales the restructuring probability as 1/(20T). The more threads, the rarer each thread's restructures, which bounds total writer contention. — [arXiv 2606.28889](https://arxiv.org/html/2606.28889)

### Inferences
- **Rerank under path-copying.** A rerank is delete(x) + insert(x, new rank), and both touch only the search path to x plus the zipped/unzipped spines. Doing both on a private path copy and publishing once makes the rerank atomic for readers. No reader can observe x as transiently absent, which an in-place delete-then-insert would allow. This is the strongest argument for path-copying over in-place OLC here.
- **Cost estimate (inference).** With a depth of about 20-30 nodes and reranks at 0.5-2% of lookups, path-copying adds roughly 0.1-0.6 node allocations per lookup amortized. Most are reclaimed in EBR batches. That is cheap compared with a counter write on every lookup.
- **Demotion sweep.** This should not be one huge in-place pass. Options:
  1. Incremental: demote k nodes per writer step, each as its own rerank.
  2. Offline rebuild: build a fresh tree from sorted keys with new ranks in O(n), then swap the root atomically. This is like the splay-list's rebuild and is cheap for zip trees, since a zip tree can be built from sorted input in linear time by a stack-based Cartesian-tree construction.
  3. Lazy decay: store a global "epoch shift" s and interpret each node's stored weight-rank as r1 − s. Demotion then becomes a single scalar update, but this only works if all ranks shift uniformly. Heap order is preserved under a uniform shift, but r1 is floored at the base geometric rank, so this needs care.
- **In-place OLC alternative.** It avoids allocation but must handle the false-negative hazard. Per-node versions must be bumped on every node whose child pointer zip/unzip changes. The writer must lock the top of the zip/unzip region (the node above the change) and readers must validate hand-over-hand. A lookup that misses must re-validate the whole path or retry. This is harder to get right than path-copying and gives little benefit when writes are rare.

### Gaps
- No published measurement of path-copying vs. in-place optimistic updates on treaps or zip trees was found. Bonsai's numbers are for a VM-area workload, not an index.
- Whether a uniform rank shift ("lazy decay") preserves the biased-depth guarantee of zip-zip trees has not been analyzed in the literature found.

---

## Q5. Write-free read paths: sampled or per-thread access logging feeding a background restructurer

### Takeaway
Main-memory engines avoid per-access bookkeeping on the read path. Siberia/Hekaton logs a sample of accesses and estimates hotness offline with exponential smoothing, and LeanStore uses optimistic (write-free) reads with hotness decided elsewhere. The concurrent self-adjusting trees all sample (p ≈ 1/100 or 1/(cT)) or use approximate counters. The project should move frequency counting off the shared node.

### Cited Findings
- Levandoski, Larson, Stoica (ICDE 2013), "Identifying Hot and Cold Data in Main-Memory Databases":
  - They log record accesses (optionally sampled) and estimate frequencies offline with exponential smoothing.
  - This gives more accurate estimates and higher hit rates than the best caching techniques.
  - The fastest algorithm analyzes a 1-billion-access log "in sub-second time" on a workstation.
  - They reject per-record LRU-style bookkeeping because of "the high overhead of caching in a database system optimized for main memory."
  - — [Levandoski et al., MSR page](https://www.microsoft.com/en-us/research/?p=163906); [PDF](https://cs.adelaide.edu.au/~wei/sublinks/papers/10.1.2013ICDE.Identifying%20Hot%20and%20Cold%20Data%20in%20main-memory%20databases.pdf)
- A secondary summary reports that sampling only 10% of the access log reduced estimation accuracy by about 2.5% (not verified in the primary paper). — [blog summary](https://bnm3k.github.io/blog/project-siberia-hot-cold-id)
- Eldawy, Levandoski, Larson (VLDB 2014), "Trekking Through Siberia": a full hot/cold framework in Hekaton with separate hot and cold stores and online migration. It costs "an acceptable 7-14% throughput loss" at realistic cold-access rates. — [VLDB 2014 PDF](https://www.vldb.org/pvldb/vol7/p931-eldawy.pdf)
- LeanStore's optimistic page latches make B-tree point lookups latch-free (no shared writes). — [LeanStore](https://www.cs.cit.tum.de/dis/research/leanstore)
- In the splay-list, sampling at p = 1/100 turned a 0.60-0.85x slowdown (p = 1) into a 1.12-2.01x speedup over a skip list. At p = 1/1000, adaptation was too slow: 1.02-1.64x. — [Splay-list ar5iv](https://ar5iv.labs.arxiv.org/html/2008.01009)
- The 2026 splay-based tree's 6-bit Morris counter was slightly faster than its exact 64-bit fetch-and-add counter on update workloads. — [arXiv 2606.28889](https://arxiv.org/html/2606.28889)

### Inferences
Three options for the read path, ordered by write-freedom:
1. **Morris or probabilistic counter in the node.** A lookup writes with probability 2^−r. Hot keys almost never write, so contention on hot cache lines disappears. The write triggers the power-of-two rerank directly. Minimal change to the existing design.
2. **Sampled per-thread logs.** With probability p (about 1/64 to 1/128), a reader appends the key (or node pointer) to a thread-local ring buffer, with no shared write. A background restructurer thread drains the buffers, keeps the decayed frequency table (exponential half-life), and issues reranks and demotions as the single writer. This matches the Siberia architecture. It makes the read path write-free and keeps all tree mutation in one thread.
3. **Per-thread sharded counters** summed by the restructurer. These are exact but cost memory per node per thread. Not recommended.
- The project already measured that only 0.5-2% of lookups trigger reranks. With option 2, the restructurer's load is bounded by the sampling rate, and the reader's cost is one RNG call plus, rarely, a thread-local store.

### Gaps
- No primary source reports the throughput cost of sampled thread-local logging on a tree's read path specifically.
- The 10%-sampling and 2.5%-accuracy figure is from a secondary source.

---

## Recommended concurrency design for the learned zip-zip tree

This section is a synthesis and inference from the cited sources above. It is the project-specific recommendation.

**R1. Readers are wait-free and write nothing shared.**
- Readers load `root` with `memory_order_acquire` inside an EBR critical section. This means announcing the local epoch, which is a store to a thread-private padded cache line, and is DEBRA-style.
- Readers traverse immutable nodes: key, value pointer, rank pair, and child pointers are never mutated after publication.
- There is no validation and no retry, so lookups never see a half-zipped tree.

**R2. A single writer (or a writer mutex) does all structural changes by path-copying.**
- Inserts (unzip), deletes (zip), and reranks (zip + unzip of one key) are built on fresh copies of the affected path and spines.
- Each change is published by one `atomic_store_explicit(&root, new_root, memory_order_release)`.
- Replaced nodes go to the writer's EBR limbo list.
- Because rerank = delete + insert is published once, x is never transiently missing.
- A writer mutex is acceptable because writes are rare. Where write throughput matters, writes can be batched: apply k operations to one private version, then publish once.

**R3. Frequency tracking leaves the node, or becomes probabilistic.**
- Preferred: sampled thread-local access logs (p ≈ 1/64-1/128, the splay-list's best p was 1/100) drained by a background restructurer thread. That thread owns the decayed-frequency table and issues reranks.
- Minimal-change alternative: a Morris counter in the node (6 bits, increment with probability 2^−r). The rare increment is the power-of-two crossing and enqueues a rerank request for the writer. It does not restructure inline.

**R4. The demotion sweep runs in the background and is versioned.**
- Either rebuild the tree from sorted keys with new ranks in linear time and swap the root, or demote incrementally in small batches, each published as one version.
- Never mutate ranks in place, because ranks are read during descent and heap order must hold in every published version.

**R5. If allocation must be avoided, use in-place OLC instead of path-copying.**
- Per-node version and lock words, as in Leis et al. 2016.
- The writer locks the topmost node whose child pointer changes and bumps versions on all nodes it modifies.
- Readers validate parent versions hand-over-hand (Bronson-style). A "not found" result requires validating the entire path or a global sequence number before it is returned.

**Pitfalls to document in the project:**
1. **False negatives during in-place zip/unzip.** A reader can be stranded in the wrong spine. This only applies to R5 and is eliminated by path-copying.
2. **Data races in C11.** Every field read speculatively must be an atomic load. Plain reads plus a version check are undefined behavior in C11, even if they "work" on x86.
3. **Infinite loops or segfaults under OLC.** Inconsistent pointers can form cycles or point to freed nodes. Validate before dereferencing and rely on EBR so freed memory is never unmapped while readers may hold it (Leis et al. 2016).
4. **EBR stalls.** A reader descheduled inside a critical section blocks reclamation (the DEBRA limitation). Bound critical sections to one operation and never hold one across I/O or a scan that yields.
5. **Batch-free versus the allocator.** Freeing large EBR batches defeats jemalloc/tcmalloc thread caches ("Are Your Epochs Too Epic?", 2024). Free in small amortized chunks.
6. **False sharing.** Hot nodes near the root must not share cache lines with any mutable metadata. Keep epoch announcements and log buffers per thread and cache-line padded.
7. **Rank ties and random-bit consumption.** In the writer, rank regeneration must use a writer-local RNG. Readers that sample need their own thread-local RNG (no shared `rand()`).
8. **Expected wins only under skew.** Report learned-mode throughput against the static tree on uniform workloads too. Every concurrent self-adjusting paper (CBTree, splay-list, 2026 splay-based tree) shows the non-adjusting baseline winning on uniform or mild skew.
9. **Linearizability of the rerank.** With path-copying, the linearization point is the root store. With a background restructurer, a reader can see a slightly stale weight. This is fine for performance, but it should be stated as relaxed adaptivity, consistent with the splay-list's approximate-counter guarantees.

### Gaps (design-level)
- No published implementation of R1-R4 for zip or zip-zip trees exists. The design combines Bonsai (path-copying + RCU), the splay-list (sampling), and Siberia (offline frequency estimation). It should be validated by the project's own benchmarks: 1-8 threads, read-only vs. 1-5% writes, uniform vs. Zipf, and learned vs. static.
