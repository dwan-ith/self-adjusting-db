# Prior-art check for the canonical storage engine (Gate G1)

Date: 2026-12-23. Question: does earlier work already show a storage engine whose on-disk tree is canonical (same data, same tree) **and** fast when DRAM is much smaller than the data?

> **Update, 2026-12-24.** The plan at the end is superseded. The B+-tree with a
> record cache already existed (`zzt`) and was measured: with 1M records on
> YCSB-C it needs about as many reads as `szxp` and far fewer bytes. The engine
> is now a canonical B-tree (`engine/src/cbt.c`, `docs/cbt_theory.md`) built on
> the split rule of the PODS 2024 paper below, which has since been read in
> full. All three trees, each with and without the same record cache, are
> compared by `engine/bench/bench_cdb.c`; that comparison is not finished.

**Verdict: conditional pass.** I found no work that shows this combination. But several parts of our story are already taken, and the claim has to be narrower than planned. This was a targeted search, not a systematic review.

How well each source was checked:
- **Read**: relevant passages read in the paper or page itself.
- **Partial**: abstract, metadata, or part of the text.
- **Second-hand**: search summary only. Do not cite before reading.

## What each work leaves open

| Work | Checked | What it already has | What it does not have |
|---|---|---|---|
| **SIRI analysis** (Yue et al., SIGMOD 2020, arXiv 2003.02090) | Read | Defines structurally invariant indexes. POS-Tree reads at 0.95–1.06x of a Merkle B+-tree baseline and writes at 1.04–1.9x of it. | At most 2.56M records on a 32 GB machine. The text never mentions SSDs, buffer pools or eviction. Throughput did not change with skew. The baseline is itself a copy-on-write Merkle tree, not an ordinary B+-tree. |
| **ForkBase** (Wang et al., 2018, arXiv 1802.04949) | Partial (keyword passages) | POS-Tree inside a real distributed store with chunk storage. | No limited-DRAM study or record cache in the passages checked. |
| **Dolt / DoltLite** (DoltHub docs and posts, 2025–2026) | Read | Canonical prolly tree in a production SQL database. Dolt reports matching MySQL on sysbench. DoltLite vs SQLite: reads 1.20x slower, batched writes 1.67x, autocommit writes 4.0x. | DoltLite's tests use 100,000 rows, in memory except autocommit writes. The Dolt/MySQL post does not say whether data fits in memory. Inner nodes hold child hashes. No record cache mentioned. |
| **MHOT** (USENIX Security 2026, arXiv 2606.11736) | Partial | Deterministic structure regardless of insertion order, disk-backed through RocksDB with a 2 GB cache, hashing deferred to commit. | Blockchain state, reported at 100k–1M keys. No DRAM sweep found, no hot-record cache described. |
| **Huffman-Merkle Tree** (Shangguan, Yaish, Malkhi, Aug 2026, arXiv 2608.25206) | Read | Puts access heat **into the authenticated tree**: hot tier plus cold tier, count-min sketch, migration. | Measures hashed bytes and proof size, not storage I/O. Its layout depends on access history. **This is the opposite design to ours.** |
| **QMDB** (arXiv 2501.05262) | Read (HTML) | One SSD read per lookup, Merkle work in memory, about 2.3 B DRAM per entry in its hybrid setup. | Not canonical: the root depends on the order of operations. No ordered range scans for users. |
| **Anti-Persistence on Persistent Storage** (Bender et al., PODS 2016) | Read | History-independent external-memory dictionaries with proofs. | Weak history independence. The experiment is on the packed-memory array, about 7x slower than a normal one. No caching design. |
| **History-Independent Dynamic Partitioning** (Bender, Farach-Colton, Goodrich, Komlós, PODS 2024) | Partial (abstract) | Optimal history-independent partitioning into groups of Θ(B), the theory under B-tree-like leaves. | No experiments mentioned in the abstract. |
| **Storage integrity / Dynamic Merkle Trees** (Burke et al., S&P 2025, arXiv 2504.07041; FAST 2025) | Partial | Asynchronous hashing for block devices, and hash trees that adapt to skew. | Block devices, not an ordered key-value store. |
| **Partially materialized digests** (Mouratidis et al., VLDB Journal 2009) | Second-hand | Keeps Merkle digests in an index separate from the data index. | Not read. The page needs a login. |
| **Bf-Tree** (PVLDB 2024) | Second-hand here | Record-level caching above leaf pages. | No canonical variant found. |

## What we can no longer claim

1. **"Canonical storage is slow."** In memory the read cost is about 0–20%, and Dolt reports parity with MySQL. The cost is large only for small commits (4x).
2. **"First canonical tree on disk."** Dolt, ForkBase and MHOT came first.
3. **"First to keep Merkle hashes out of the routing nodes"** or **"first to defer hashing."** Both ideas have precedents.
4. **The record cache.** That is Bf-Tree's idea.
5. **Hash-ranked levels.** Merkle Search Trees and B-skip lists have them.

## What still looks open

> When DRAM is a few percent of the data, what does a canonical tree cost, and can that cost be removed without giving up canonical shape?

Our answer, if the experiments hold: yes. Keep heat out of the tree. Adapt only in a DRAM layer of disposable copies, and keep digests out of the DRAM-resident routing levels.

- The Huffman-Merkle Tree makes a good contrast: it adapts the authenticated tree itself, so the root depends on access history.
- Our own szxr result (heat in the ranks) shows that this buys little I/O.

## The weakness a reviewer will find first

Our read savings come mostly from the record cache and pinned routing levels. Neither needs a canonical tree. So a reviewer will ask two things:

1. **Does an ordinary B+-tree with the same record cache do just as well?** If so, canonical shape gives no speed benefit. That is fine, but the claim must then be "canonical at no extra cost", not "faster because canonical".
2. **Does a prolly tree with the same record cache do just as well?** If so, our tree adds little over existing ones, and the contribution is the rule and the study, not the engine.

Neither has been measured. They matter more than hashing cost, so they should come first.

## Change to the plan

Run this comparison before adding Merkle hashing, all on the same storage layer and DRAM budget:

| Tree | Page cache only | With the same record cache |
|---|---|---|
| B+-tree | have (`btree`, `btreep`) | **to build** |
| Prolly tree (hashes in inner nodes) | **to build** | **to build** |
| szx | have (record share 0) | have (`szxp`) |

- **Continue** if szx with the cache is within about 5% of the B+-tree with the cache, and at least 20% better than a plain prolly tree on skewed workloads.
- **Reframe as a study** (Option 2 in the handoff) if the prolly tree with the cache matches szx.
- **Stop** if the B+-tree with the cache clearly beats szx.

## Still to read before writing the paper

Merkle Search Trees (SRDS 2019), Golovin's B-treap and B-skip-list, Partially Materialized Digests, LETUS (SIGMOD Companion 2024), FastVer (SIGMOD 2021), and the full texts of MHOT and the PODS 2024 paper.

## Sources

- https://arxiv.org/abs/2003.02090
- https://arxiv.org/abs/1802.04949
- https://dolthub.com/blog/2026-06-08-how-fast-is-doltlite/
- https://www.dolthub.com/blog/2025-12-12-how-dolt-got-as-fast-as-mysql/
- https://www.dolthub.com/docs/architecture/storage-engine/prolly-tree
- https://arxiv.org/html/2606.11736
- https://arxiv.org/abs/2608.25206
- https://arxiv.org/html/2501.05262v3
- https://www3.cs.stonybrook.edu/~bender/newpub/2016-BenderBeJo-PODS-history-independent.pdf
- https://par.nsf.gov/biblio/10654894
- https://arxiv.org/abs/2504.07041
- https://www.usenix.org/system/files/fast25-burke.pdf
- https://vldb.org/pvldb/vol17/p3442-hao.pdf
