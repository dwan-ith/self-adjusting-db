# Prior-art check for szx (Dec 2026)

What szx claims, and the closest published work for each claim.

| szx idea | Closest prior art | Verdict |
|---|---|---|
| **Frontier record tier.** Hot records are kept in DRAM next to their leaf, addressed by the leaf's id and found by the normal root-to-leaf descent. Write-back absorbs updates. Scans merge locally per leaf. | **Bf-Tree** (Hao et al., PVLDB 17, 2024). Each leaf has at most one variable-size *mini-page* in DRAM, reached through the leaf's page id in the mapping table. A mini-page caches hot records (admitted with ~1% probability), absorbs writes, caches range gaps, and grows into a full mirror of the leaf for scans. Eviction uses reference bits, inner nodes are pinned, and recovery is snapshot + WAL. Bf-Tree compares against RocksDB, B-Tree, LeanStore and 2-Tree. | **Already published.** This is essentially Bf-Tree's mini-page. It cannot be claimed as new. |
| **Single index vs two trees.** No separate hot index, unlike 2-Tree. | Bf-Tree (above). Tiered-Indexing (Zhou, Hao, Yu, Stonebraker, VLDB Journal 34:45, 2025) generalizes 2-Tree and compares against record caching. | Not new. |
| **Density-aware admission.** Admit a record only if its heat is concentrated compared with its leaf-mates; leave evenly hot leaves to the page cache. | Dual buffering (Kemper & Kossmann, VLDB '94): keep a page whole if enough of its objects are used, otherwise extract objects. HAC (Castro et al., SOSP '97): keeps hot objects of low-usage pages. AMG-Buffer (Wang & Jin, Future Internet 2021): a "clustering rate" of hot tuples per page picks page vs tuple granularity. Bf-Tree: a mini-page grows to a full page when the leaf is hot. | **The idea is old.** Our version, a sketch-based comparison of record heat with the leaf's mean heat at admission time, is a refinement at most. |
| **Canonical (history-independent) shape from key hashes.** | Golovin's B-treaps and B-skip-lists; Bender et al. (PODS 2016) on history-independent external-memory structures; Prolly trees (Dolt) and Merkle Search Trees use content-defined, hash-chosen boundaries in production. | Not new as a structure. |
| **Log-only recovery with no structure-change logging.** | Any engine with shadow-paged checkpoints plus logical redo gets this, including our own B+-tree baseline (`dbt`). Bf-Tree uses snapshot + WAL. | **Not a distinguishing property:** the canonical shape is not what enables it. |
| **Variable-size, 100% full leaves (no fill-factor slack).** | Umbra (variable-size pages); Bf-Tree (variable mini-pages); prolly-tree leaves. | Small engineering point, not a contribution. |

## Consequences
1. As designed, szx is a re-derivation of Bf-Tree plus older density ideas. A Q1 paper built on it would be rejected for novelty.
2. Bf-Tree is open source (Rust) and is now a **mandatory baseline** for anything in this space.
3. Our measured gain (34% fewer reads than a B+-tree on scattered skew at 5% DRAM) is what the Bf-Tree line of work predicts. It confirms the engineering, not a new idea.

## Where something new might still exist (to be checked before investing)
- **Principled admission across granularities.** Bf-Tree admits records at a fixed ~1% probability and promotes pages by growth. A cost-benefit rule (expected hits per byte, record vs page, from sketches), with a regret or competitive-ratio bound, would be a theory-plus-system contribution. It needs a head-to-head against Bf-Tree's rule, and it still overlaps HAC/AMG conceptually.
- **Uses of the canonical shape that B-trees cannot offer:** bit-identical replicas and snapshots from the same key set, cheap structural diff and sync between nodes (the prolly-tree idea) inside a buffer-managed, crash-safe engine, or deterministic physical layout for verifiable storage. This would be a different paper from "faster under skew".

## Sources
- Bf-Tree: https://vldb.org/pvldb/vol17/p3442-hao.pdf
- Tiered-Indexing: https://link.springer.com/10.1007/s00778-025-00928-6
- 2-Tree: https://www.cidrdb.org/cidr2023/papers/p57-zhou.pdf
- HAC: http://pmg.csail.mit.edu/papers/hac-sosp97.pdf (host unreachable during this check; the rule is as summarized by later papers)
- AMG-Buffer: https://mdpi.com/1999-5903/13/12/303
- AdCache (EDBT 2026), adaptive block/row cache split for RocksDB: https://openproceedings.org/2026/conf/edbt/paper-89.pdf
- AC-Key (ATC 2020): https://www.usenix.org/system/files/atc20-wu-fenggang.pdf
- History-independent B-trees (PODS 2016): https://www3.cs.stonybrook.edu/~bender/newpub/2016-BenderBeJo-PODS-history-independent.pdf
- Prolly trees: https://dolthub.com/blog/2022-06-27-prolly-chunker
