# Blocked / external-memory randomized and history-independent search structures: prior art for a "blocked zip-zip tree on disk"

Target design (for comparison): each on-disk node holds the keys of one geometric-rank band that lie between two consecutive higher-ranked keys. The shape is canonical (history-independent), and crash recovery relies on that canonicity to use only logical redo, with no structure-modification-operation (SMO) logging.

Verification legend: **[V]** means the claim was checked against the paper's or spec's own page text (abstract, HTML, spec). **[S]** means it comes from a search-result summary or snippet only. **[I]** means it is my inference.

## Q1. Golovin's B-treap (ICALP 2009) and B-skip-list (2010): construction, bounds, implementations

### Takeaway
Both are uniquely represented external-memory B-tree alternatives with O(log_B n) depth. The B-treap is built bottom-up from a block layout of a binary treap, using Blelloch–Golovin treap partitioning. It is not a "contract by rank band" construction. The B-skip-list is the skip-list-based simpler variant. I could not read its exact blocking rule from the full text, so whether it is literally "one level-band between two higher-level keys per block" is unverified. Neither has a known storage-system implementation, and neither is used for recovery.

### Cited Findings
- **B-treap [V].** This is the first uniquely represented data structure for an external-memory model, a B-tree analogue. Unique representation means each logical state maps to exactly one machine state — [Springer, ICALP 2009](https://link.springer.com/chapter/10.1007/978-3-642-02927-1_41)
- **B-treap bounds [S].** Depth O(log_B n), linear space whp, efficient 1-D range queries. The construction is treap-based and node placement uses the Blelloch–Golovin treap partitioning technique — [Sciweavers listing](https://www.sciweavers.org/node/48666); [golovin2009b PDF mirror](https://g-trees.github.io/g_trees/assets/references/golovin2009b.pdf)
- **B-treap details, as characterized by Safavi & Seybold [V].**
  - It is built bottom-up from a block layout of a binary treap.
  - Updates cost expected O(δ⁻¹ log_α n) block writes, but only when α = Ω((ln n)^{1/(1−δ)}), i.e. polylogarithmic block size.
  - Weaknesses: the restrictive block-size condition, logarithmic write cost, an involved update algorithm, and an experimentally observed load factor near 1/3.
  - The only experimental data in the literature comes from Golovin's own paper.
  - Source: [Safavi & Seybold, WADS 2025 HTML](https://drops.dagstuhl.de/storage/00lipics/lipics-vol349-wads2025/html/LIPIcs.WADS.2025.47/LIPIcs.WADS.2025.47.html)
- **B-skip-list [V].** arXiv 1005.0662, v1 dated 5 May 2010, 13 pages, cs.DS and cs.DB. No venue is listed.
  - Claims depth O(log_B n), linear space whp, and efficient 1-D range queries.
  - Has "most of the guarantees of the B-treap" while being "vastly simpler and easier to implement".
  - The paper has sections on "Uniquely Represented Dynamic Memory Allocation" (fixed- and variable-length keys) and a figure named "skiplist_blocks". The section contents were not readable.
  - Source: [arXiv abs](https://arxiv.org/abs/1005.0662); [PDF](https://arxiv.org/pdf/1005.0662)
- **B-skip-list weaknesses, per Safavi & Seybold [V].** It needs a complex history-independent hash table for key strings, and it only gives an O(log n) depth bound, i.e. not whp O(log_B n) — [WADS 2025](https://drops.dagstuhl.de/storage/00lipics/lipics-vol349-wads2025/html/LIPIcs.WADS.2025.47/LIPIcs.WADS.2025.47.html)
- **B-skip-list weaknesses, per G-trees authors [V].** It "still involves a tuning parameter", a nontrivial invariant, and hash-table memory management. They note that even its author recommends simpler alternatives — [G-trees](https://g-trees.github.io/g_trees/)
- **Folklore B-skip list [S].** Bender et al. (PODS 2016) state that the folklore B-skip list, which promotes elements with probability 1/B, has best possible whp insert bounds of only Θ(log N) I/Os. Their HI EM skip list improves this to O(log_B N) — [NSF PAR copy of the PODS paper](https://par.nsf.gov/servlets/purl/10027800) (snippet via search)

### Inferences
- [I] The B-treap's grouping comes from a treap-partitioning layout (subtrees cut into blocks). It is not a rank band, so it is structurally further from the target than the B-skip-list or G-trees are.
- [I] The folklore B-skip list promotes with probability 1/B and stores each level's run between consecutive promoted keys in a block. That is essentially the rank-band idea, and Bender et al. explicitly analyze it as having poor whp bounds. This is the closest classical antecedent to "one rank band per node".

### Gaps
- The exact B-skip-list block rule, its theorems, and whether Golovin implemented it could not be read: the PDF text was not extractable and the ar5iv conversion failed.
- Golovin's 2010 CMU thesis ("Uniquely represented data structures with applications to privacy") was not located or verified. I did not verify whether the B-skip-list was later published in a venue.

## Q2. Safavi & Seybold RBST, "blocked treap / B-zip" work, Bender et al. HI EM skip list and HI CO B-tree, HI dynamic partitioning

### Takeaway
- The Safavi & Seybold RBST is the strongest theoretical uniquely represented blocked treap. Each internal block holds the α smallest-priority keys of its subtree, which is a "contracted treap" by priority order rather than by rank band. It is analysis-only, with no implementation.
- Bender et al. give history-independent EM skip lists and cache-oblivious B-trees (PODS 2016), and history-independent dynamic partitioning that makes B-trees themselves HI (PODS 2024).
- No "B-zip tree" paper was found. The closest is the G-trees "k-zip-tree" (see Q3).

### Cited Findings
- **RBST identity [V].** "B-Treaps Revised: Write Efficient Randomized Block Search Trees with High Load" by R. Safavi and M. P. Seybold. arXiv 2303.04722, March 2023; published at WADS 2025, LIPIcs vol. 349, paper 47 — [arXiv](https://arxiv.org/abs/2303.04722); [LIPIcs](https://drops.dagstuhl.de/entities/document/10.4230/LIPIcs.WADS.2025.47); [ISTA record](https://research-explorer.ista.ac.at/record/20536)
- **RBST construction [V].**
  - Keys are inserted in ascending order of random priority into an empty block search tree.
  - Each internal block holds the α keys with the smallest priorities in its subtree, with fan-out α+1. α=1 gives a treap.
  - Child pointers store subtree counts.
  - Subtrees with fewer than α+β keys (β=Θ(α²/ε)) are stored as "buffers" whose fan-out depends on weight, to fix nearly empty leaves.
  - The layout depends only on the key set and the priorities, so it is uniquely represented.
  - Source: [WADS 2025 HTML](https://drops.dagstuhl.de/storage/00lipics/lipics-vol349-wads2025/html/LIPIcs.WADS.2025.47/LIPIcs.WADS.2025.47.html)
- **RBST bounds [V].**
  - Expected search O(ε⁻¹ + log_α n) block reads.
  - Load factor ≥ 1−ε for ε ∈ (0,1/2].
  - Updates O(ε⁻¹ + log_α(n)/α) expected block writes, which is O(1/ε) when α=Ω(log n/log log n).
  - Partial-rebuild updates use O(1) blocks of memory.
  - Depth whp is O(ε⁻¹ + log_α n) only for α = polylog n.
  - No implementation or experiments; databases and recovery are not discussed.
  - Sources: [arXiv abs](https://arxiv.org/abs/2303.04722); [WADS HTML](https://drops.dagstuhl.de/storage/00lipics/lipics-vol349-wads2025/html/LIPIcs.WADS.2025.47/LIPIcs.WADS.2025.47.html)
- **RBST on Bender's EM skip list [V].** Safavi & Seybold say it has only a weaker form of history independence and logarithmic block writes — [WADS HTML](https://drops.dagstuhl.de/storage/00lipics/lipics-vol349-wads2025/html/LIPIcs.WADS.2025.47/LIPIcs.WADS.2025.47.html)
- **Bender et al., PODS 2016 [S].** "Anti-Persistence on Persistent Storage: History-Independent Sparse Tables and Dictionaries". Bender, Berry, Johnson, Kroeger, McCauley, Phillips, Simon, Singh, Zage. PODS 2016, pp. 289–302, DOI 10.1145/2902251.2902276.
  - Gives an HI packed-memory array, an HI cache-oblivious B-tree, and an HI external-memory skip list.
  - Skip list bounds: O(log_B N) I/O queries and amortized O(log_B N) updates whp.
  - Motivation is privacy, e.g. Word "Fast Save" leaking old versions, and secure deletion.
  - Sources: [Sandia](https://www.sandia.gov/research/publications/details/anti-persistence-on-persistent-storage-history-independent-sparse-tables-an-2016-06-15/); [Stony Brook](https://researchconnect.stonybrook.edu/en/publications/anti-persistence-on-persistent-storage-history-independent-sparse/); [talk slides](https://www.cs.stonybrook.edu/~bender/talks/2016-BenderBeJo-PODS-hipma-talk.pdf); [paper PDF](https://www.cs.williams.edu/~shikha/hi-pma.pdf)
- **"History-Independent Dynamic Partitioning" [S].** Bender, Farach-Colton, Goodrich, Komlós; the search summary places it at PODS 2024.
  - Maintains an HI partition of an ordered dynamic set into groups of size Θ(B). B-tree split/merge is not HI, and this primitive makes ordinary B-trees, skip lists, and fusion trees HI.
  - Cites Golovin's B-treap and B-skip-list and Bender et al.'s 2016 structures as earlier workarounds.
  - Sources: [NSF PAR](https://par.nsf.gov/servlets/purl/10514506); [DOI 10.1145/3651609 via Unpaywall](https://unpaywall.org/10.1145%2F3651609)
- **SIGMOD Record survey [S].** A SIGMOD Record (2025) article on history independence by Bender et al. exists — [SIGMOD Record PDF](https://sigmodrecord.org/publications/sigmodRecord/2503/pdfs/06_history-bender.pdf)

### Inferences
- [I] On the RBST: blocks are "top-α by priority within a subtree", which produces whole-subtree contraction. In the target, nodes are "all keys of one rank band between two higher-ranked keys", which is skip-list/zip-tree style. These are different partitioning rules, even though both are canonical given priorities.
- [I] On Bender's HI dynamic partitioning: it reaches history independence via randomized partition boundaries over an arbitrary B-tree. It does not use geometric rank bands.
- [I] Taken together, the theory line (Golovin, Bender, Safavi–Seybold) is motivated entirely by privacy and anti-forensics. None of these works uses canonicity for durability.

### Gaps
- The "2026 ACM" version of "History-Independent Dynamic Partitioning…with Applications to B-Trees, Skip Lists and Fusion Trees" (possibly a journal version) was not verified. I found only the 2024 PODS-era record.
- I did not read the exact bounds of the 2024 paper.
- No paper titled "B-zip tree" or "blocked zip tree" was found.

## Q3. Skip lists / skip trees blocked for external memory or cache, including G-trees (k-zip-trees)

### Takeaway
The closest prior art to the target's node rule is **G-trees** (Farmer and Meyer). A G-node is the set of rank-r items between two consecutive rank-(r+1) items, i.e. exactly "one geometric-rank band between two higher-ranked keys". The authors show G-trees equal Spiegel & Reynolds' dense skip trees, and they propose "k-zip-trees" with expected node size k and an external-memory/disk motivation.

G-trees has a Rust experiments repo, but it is not a storage engine, and it says nothing about recovery, logging, or replication.

### Cited Findings
- **G-trees definition [V].** Each item has a pseudorandom geometric rank. Maximal-rank items form a G-node, and items between consecutive ones form subtrees. The authors write that G-nodes can be viewed as "disjoint subsets formed by splitting the (sorted) items of rank r at values of rank r+1" — [G-trees](https://g-trees.github.io/g_trees/)
- **G-tree instances [V].**
  - G-nodes as sorted linked lists give zip-trees.
  - Recursive self-instantiation gives zip-zip-trees.
  - Lists of up to about k items give k-zip-trees, using p = 1−1/k, with expected G-node size k.
  - Insert and delete are built from unzip (split) and zip (join).
  - Source: [G-trees](https://g-trees.github.io/g_trees/)
- **G-tree bounds and history independence [V].**
  - Expected G-node count is n/k+1, with a Chernoff deviation bound.
  - The probability of much larger nodes decays exponentially.
  - Height is O(log n) whp, roughly log_k n + const.
  - Shape is history-independent if ranks are a pseudorandom function of the items and the inner set structure is history-independent.
  - Motivation cites "secondary storage", "block storage", aligning nodes to "disk block sizes", and being "well-suited for external memory models".
  - Rust experiments (MIT license) at github.com/g-trees/gtree_experiments.
  - Not mentioned: crash recovery, logging, replication, diffing.
  - Authors are listed as Carson Farmer (Textile) and Aljoscha Meyer (TU Berlin). No venue or date is visible on the page.
  - Source: [G-trees](https://g-trees.github.io/g_trees/)
- **G-trees and related structures [V].**
  - "The G-trees are exactly the dense skip-trees of Spiegel and Reynolds Jr" (viewed as trees of G-nodes).
  - Merkle search trees "independently reinvent skip-trees" with flexible probabilities but without compressing empty vertices.
  - Source: [G-trees](https://g-trees.github.io/g_trees/)
- **Dense skip tree [S].** Spiegel & Reynolds, 2009 University of Virginia technical report. A cache-conscious, compact variant of Messeguer's skip tree with expected O(log n) operations. It is benchmarked faster than skip lists and a balanced BST when the working set exceeds cache. It was extended to a lock-free concurrent setting in Spiegel's 2011 dissertation — [UVA LibraOpen](https://libraopen.lib.virginia.edu/public_view/bg257f06r); [PDF mirror](https://g-trees.github.io/g_trees/assets/references/spiegel2009dense.pdf); [dissertation](https://mspiegel.github.io/publications/michael-spiegel-dissertation.pdf)
- **Zip trees [S].** Tarjan, Levy, Timmel: geometric ranks, max-heap-ordered by rank, updates by unzip/zip instead of rotations — [arXiv 1806.06726](https://arxiv.org/abs/1806.06726v4). The zip-zip tree is by Gila, Goodrich, Tarjan (2023) — [arXiv 2307.07660](https://www.arxiv.org/pdf/2307.07660)

### Inferences
- [I] The target's node rule (one rank band between two higher-ranked keys, larger geometric base) appears to be the k-zip-tree, or dense skip tree, with k ≈ B. The structural idea is therefore not new.
- [I] Novelty must rest on the systems side: buffer-managed paging, page layout, and using canonical shape for logical-redo-only recovery. G-trees has an experiments repo, not a DBMS engine.
- [I] On a Bender-style caveat: rank-band blocking with p ≈ 1/B has heavy-tailed node sizes. Bender et al. show Θ(log N) whp insert bounds for the folklore 1/B B-skip list, so a disk engine must handle oversized bands, e.g. by overflow pages or an inner structure. This is the problem zip-zip/G-tree recursive inner structures or RBST "buffers" address.

### Gaps
- No on-disk, skip-list-based OLTP storage engine was found within the scope checked. LevelDB/RocksDB skip lists are in-memory memtables only. "SkipDB" was not investigated or verified.
- The G-trees writeup's publication venue and date were not confirmed. The last ~13k characters of the page were not read.

## Q4. Content/hash-defined B-trees: Prolly trees (Dolt/Noms), Merkle Search Trees, atproto MST

### Takeaway
- **MST / atproto MST:** "level = number of leading zero hash bits / bits-per-level", i.e. a geometric hash rank. This is the same band rule as the target, but uncompressed, keeping empty intermediate nodes.
- **Prolly trees (Dolt):** boundaries come from a hash and size pattern over a sequence, bottom-up, rather than from a per-key rank.
- **Dolt** is the only one that is a real SQL OLTP database. It is crash-recoverable through an append-only chunk journal of content-addressed chunks plus fsynced root records (a copy-on-write, shadow-paging style design). It is not an in-place buffer-managed engine with logical-redo WAL.
- **atproto** uses canonical shape for diffing and sync, including validating diffs by inverting logical operations to reproduce the previous root hash.

### Cited Findings
- **atproto MST [V].**
  - A key's depth is floor(leading zero bits of SHA-256(key) / 2), so fanout is about 4.
  - The top node holds the highest-depth keys, with subtrees linked between keys.
  - Empty intermediate nodes are kept so links never skip a depth.
  - Prefix compression is mandatory so all implementations build identical trees.
  - Shape is "deterministic based on the current key/value content".
  - Uses: the root CID goes into signed commits; diffs ship new MST nodes plus extra nodes needed for "operation inversion", and inverting the ops should reproduce the previous root hash.
  - Source: [atproto repository spec](https://atproto.com/specs/repository)
- **Other MST implementations [S].** One implementation counts leading zeros with about 5 zeros per level for fanout ~32 and cites Auvolat & Taïani (HAL hal-02303490) — [arroba mst.py](https://arroba.readthedocs.io/en/stable/_modules/arroba/mst.html). persistent-sorted-set uses level = leading zeros / zeros-per-level, so a level-L key is a boundary at all lower levels — [cljdoc](https://cljdoc.org/d/org.replikativ/persistent-sorted-set/0.4.125/doc/content-defined-boundaries-merkle-search-tree-prolly-mode-)
- **Merkle Search Trees origin [V, via G-trees reference list].** Auvolat & Taïani (2019), "Merkle search trees: Efficient state-based CRDTs in open networks" — [G-trees refs](https://g-trees.github.io/g_trees/). I did not read the original paper.
- **Prolly trees in Dolt [S].**
  - Chunk boundaries occur when a rolling-hash value matches a low-probability pattern, and the pattern sets the average chunk size (~4 KB).
  - Dolt's newer chunker also factors in current chunk size, because buzhash behaves poorly on sorted, low-entropy keys.
  - Sources: [Dolt docs](https://docs.dolthub.com/architecture/storage-engine/prolly-tree); [DoltHub blog 2022](https://www.dolthub.com/blog/2022-06-27-prolly-chunker/); [DoltHub 2024](https://dolthub.com/blog/2024-03-03-prolly-trees)
  - Original concept: Boodman et al. 2016 "Prolly Trees: Probabilistic B-Trees" (Noms) — [G-trees refs](https://g-trees.github.io/g_trees/)
- **Prolly tree locality [S].** In the patent-family formulation, a boundary depends only on the item and the previous N−1 items (the rolling window). An insert or delete has a small probability of changing existing boundaries — [US11520780](https://patents.google.com/patent/US11520780)
- **Dolt durability [S].**
  - A single journal file per database holds chunk records and root records.
  - Chunks may be written lazily, and the root record is fsynced before a commit is acknowledged.
  - On startup Dolt scans the journal and takes the last valid root.
  - It replaced per-commit NBS table files.
  - Sources: [Journaling Chunk Store 2023](https://dolthub.com/blog/2023-03-08-dolt-chunk-journal); [Journal data-loss detection 2025](https://www.dolthub.com/blog/2025-12-10-journal-data-loss-detection); [Storage review 2024](https://dolthub.com/blog/2024-04-17-dolt-storage-review)
- **G-trees on prolly trees [V].** Prolly trees set node contents via a rolling hash "rather than via explicit split and join operations" — [G-trees](https://g-trees.github.io/g_trees/)

### Inferences
- [I] MST/atproto is the closest deployed system to "level = band of geometric hash rank". Its nodes are rank bands between higher-rank keys. Differences from the target: it is a content-addressed, immutable, CID-linked store with no in-place pages, no buffer manager, and no WAL, and it keeps empty nodes.
- [I] Dolt prolly trees are the closest deployed crash-recoverable OLTP engine with canonical shape. But recovery depends on immutable content-addressed chunks and root-pointer switching (shadow paging, copy-on-write), not on replaying logical redo into a canonical in-place tree. Canonicity serves structural sharing, diff, merge, and clone, not SMO-free logging.
- [I] Pebble (CockroachDB's LSM) is not a content-defined tree. Irmin was not investigated. I found no evidence that either fits this category.

### Gaps
- The original Auvolat & Taïani paper and its exact boundary rule were not read directly.
- Noms and Irmin storage internals were not verified.
- I did not verify whether any MST implementation (e.g. Bluesky PDS on SQLite) maintains a buffer-managed on-disk MST with WAL. The atproto spec covers only the logical format.

## Q5. Does any work use canonical shape to avoid SMO logging or simplify recovery?

### Takeaway
I found no paper or system that uses a history-independent or canonical index shape to make crash recovery logical-redo-only, avoiding SMO logging. The theory line motivates history independence by privacy. Hash-tree systems (Dolt, atproto) use canonicity for diffing, sync, and verification, and get durability from copy-on-write roots or journals. Conventional engines handle SMOs via ARIES/IM-style physiological logging, system transactions, or snapshot-plus-WAL.

### Cited Findings
- **Logical redo precondition [S].** Logical redo requires data structures to be "well formed (search correct)" at redo time. Autonomous "system transactions" such as page splits may not commute with logical operations — [Lomet et al., Unbundling Transaction Services (arXiv 0909.1768)](https://arxiv.org/pdf/0909.1768)
- **ARIES default [S].** ARIES-style recovery identifies the affected page physically, while the action within the page can be logical — [Silberschatz et al. slides](https://www.db-book.com/slides-dir/PDF-dir/ch19.pdf)
- **Main-memory DBs [S].** They often use redo-only logical logging and rebuild indexes rather than logging them — [Main Memory Database Recovery survey, ACM CSUR](https://dl.acm.org/doi/fullHtml/10.1145/3442197)
- **Logical index redo patent [S].** A patent describes logical index redo logs that omit physical index info, with the index tree searched during recovery. This is not related to history independence — [US 11003540](https://image-ppubs.uspto.gov/dirsearch-public/print/downloadPdf/11003540)
- **Bf-Tree [S].** Hao & Chandramouli, PVLDB 17(11) 2024. The Rust crate offers CPR-style consistent snapshots and recovery from a snapshot plus an optional WAL. An older version's WAL replay had a "todo! implement split op in wal!" placeholder, so SMOs in the WAL were not handled there — [paper](https://vldb.org/pvldb/vol17/p3442-hao.pdf); [crate README 0.5.4](https://docs.rs/crate/bf-tree/0.5.4/source/README.md); [snapshot.rs 0.4.10](https://docs.rs/crate/bf-tree/0.4.10/source/src/snapshot.rs)
- **atproto [V].** The closest "canonical shape for log/diff" use found. Diffs are validated by inverting logical operations against the new tree to reproduce the prior root hash. This is a replication and verification use, not crash recovery — [atproto spec](https://atproto.com/specs/repository)
- **Absence in the theory line [V].** Neither the RBST paper nor the G-trees writeup discusses databases or recovery. The RBST paper mentions only file-system B+-trees and persistence in passing — [WADS HTML](https://drops.dagstuhl.de/storage/00lipics/lipics-vol349-wads2025/html/LIPIcs.WADS.2025.47/LIPIcs.WADS.2025.47.html); [G-trees](https://g-trees.github.io/g_trees/)

### Inferences
- [I] In the target design, a canonical shape means the post-crash tree is a pure function of the committed key set and the rank hash. Replaying logical redo into any well-formed tree therefore converges to the byte-identical structure. This addresses Lomet's commutativity concern, because SMOs are determined by contents rather than history.
- [I] I found no prior statement of this argument, so it appears to be the most defensible novelty claim. A systems-venue search (SIGMOD/VLDB/CIDR, e.g. "deterministic SMO", "unique representation recovery", "canonical B-tree replication") is still recommended before asserting priority.
- [I] Caveat: canonical shape alone does not make page-level physical state canonical (free space, page IDs, slot order). Logical redo still needs torn-page and partial-flush handling, e.g. checkpoint consistency or rebuild of affected subtrees. Bender et al.'s HI PMA/dictionary work treats memory-layout history independence as a separate problem from shape history independence ([PODS 2016](https://www.cs.williams.edu/~shikha/hi-pma.pdf)).

### Gaps
- One extended web search found no source on "canonical/history-independent index for crash recovery or logical-only redo". The absence is a search result, not proof.
- ARIES/IM itself (Mohan & Levine 1992) and shadow-paging primary sources were not fetched. They are referenced only as standard background.

## Summary comparison table

| Structure | Grouping into nodes | Expected node size / depth | HI / unique repr. | Real storage system? | Canonical shape used for recovery / log / replication / diff? |
|---|---|---|---|---|---|
| B-treap (Golovin 2009) | Bottom-up block layout of a treap (treap partitioning) [S/V] | O(log_B n) depth; load ~1/3 observed [V via RBST] | Yes (unique repr.) [V] | Prototype experiments only [V via RBST]; no engine found | Privacy only; none found |
| B-skip-list (Golovin 2010) | Skip-list based; exact block rule unverified | O(log_B n) depth claimed [V]; RBST says only O(log n) proven [V] | Yes, plus HI memory allocation [V] | None found | None found |
| Folklore B-skip list (promote w.p. 1/B) | Level run between promoted keys [I] | Θ(log N) whp insert I/Os [S] | Shape HI if coins are hash-derived [I] | None found | None found |
| Bender et al. HI EM skip list / HI CO B-tree (PODS 2016) | HI PMA-based layout | O(log_B N) whp [S] | Weak/strong HI variants [S, V via RBST] | Research prototype (PMA experiments) [S] | Privacy/forensics only |
| HI dynamic partitioning (PODS 2024) | HI Θ(B) partitions for standard B-trees | Θ(B) nodes [S] | Yes [S] | None found | None found |
| RBST (Safavi & Seybold 2023/WADS 2025) | α smallest-priority keys of subtree per block + buffers [V] | Search O(ε⁻¹+log_α n), load ≥1−ε, writes O(1/ε) [V] | Yes [V] | No implementation [V] | None |
| Dense skip tree (2009) = G-tree [V] | One rank level between higher-level keys [V via G-trees] | Expected O(log n) ops [S] | Yes if hashed ranks [I] | Benchmarks, in-memory [S] | None |
| G-trees / k-zip-trees (Farmer & Meyer) | Rank-r items between consecutive rank-(r+1) items; p=1−1/k [V] | E[node]=k; height O(log n) whp ≈ log_k n [V] | Yes [V] | Rust experiments repo [V]; not an engine | None mentioned [V] |
| Merkle Search Tree / atproto MST | Level = leading-zero hash bits / bits-per-level; empty nodes kept [V] | Fanout ~4 (atproto) or ~32 (configurable) [V/S] | Deterministic by content [V] | Yes, Bluesky repos (content-addressed, immutable) [V] | Yes: signed commits, diff/sync, op-inversion validation [V]; not crash recovery |
| Prolly tree (Noms/Dolt) | Rolling-hash/size boundary over sequence, bottom-up [S] | ~4 KB avg chunks [S] | Content-determined (approx.; size-aware chunker) [S] | Yes, Dolt SQL DB [S] | Yes: structural sharing, diff/merge; durability by chunk journal + root records (COW), not logical redo [S] |
| Bf-Tree (VLDB 2024) | Conventional B-tree + mini-pages | n/a | No | Yes (Rust crate) [S] | Snapshot + WAL; SMO replay unimplemented in old version [S] |
