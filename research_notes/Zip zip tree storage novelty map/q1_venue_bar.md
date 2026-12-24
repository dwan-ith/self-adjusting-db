# Q1 Venue Bar for a Disk-Based Blocked Zip-Zip Tree Storage Engine (frequency-biased ranks for DRAM/SSD placement)

Verification legend: **[V-text]** = verified by reading the paper/page text in this session (PDF extracted with pdftotext); **[V-snippet]** = verified only from search-result abstract/snippet; **[I]** = my inference, not read in a source.

## Q1. Evaluation standards in accepted 2022-2026 larger-than-memory / tiered index papers

### Takeaway
The current bar, set by Bf-Tree (PVLDB 2024), vmcache (SIGMOD 2023) and 2-Tree/Tiered-Indexing (CIDR 2023 -> VLDBJ 2025): a real NVMe SSD with direct I/O, YCSB-style skewed (Zipf 0.6-1.0) point/scan/write mixes plus TPC-C for buffer managers, memory/data ratios of about 10-30%, 30-128 hardware threads with scalability plots, and baselines that include RocksDB plus LeanStore (and, for buffer managers, WiredTiger and LMDB). Open-sourcing the code is the norm. Notably, the top papers disabled logging and recovery and called it "orthogonal". Dataset size ranges from about 5 GB (2-Tree) to about 1 TB (vmcache).

### Cited Findings

**Bf-Tree (Hao, Chandramouli; PVLDB 17, 2024)** [V-text]
- Setup: YCSB-like, **200 M records x 32 B (16 B key + 16 B value)**, so about 6.4 GB raw. **2 GB memory cache.** The abstract figure cites "Zipf(0.9) with 30% memory/data". The default mix is 50% reads / 50% writes, with a warm-up, 5 repeats, and the best reported — [PVLDB PDF](https://www.vldb.org/pvldb/vol17/p3442-hao.pdf)
- Hardware: CloudLab `sm110p`, **32 hyper-threads @2.4 GHz, 128 GB RAM, 1 TB NVMe PCIe 4.0 (>600k IOPS)**, Ubuntu 22.04, kernel 5.15, ext4. io_uring kernel-polling direct I/O that bypasses the page cache. Main results use **31 threads**, with thread-scaling and latency (p50/p99) plots — [PVLDB PDF](https://www.vldb.org/pvldb/vol17/p3442-hao.pdf)
- Baselines: **RocksDB (pinned commit), a Bw-Tree-like delta B-Tree, a conventional B-Tree, LeanStore (pinned commit, in-memory sanity check), and TwoTree (2-Tree)**. A skew sweep runs from Uniform to Zipf 0.6/0.8/1.0 — [PVLDB PDF](https://www.vldb.org/pvldb/vol17/p3442-hao.pdf)
- Recovery: snapshot/logging/recovery is *designed* (Sec 5.7), but "Logging/snapshotting/checkpointing are orthogonal to the core design of Bf-Tree and are disabled for all baselines" — [PVLDB PDF](https://www.vldb.org/pvldb/vol17/p3442-hao.pdf)
- Correctness: differential fuzzing against Rust's std BTreeMap, libfuzzer with ASan, and **shuttle** for deterministic exploration of thread interleavings — [PVLDB PDF](https://www.vldb.org/pvldb/vol17/p3442-hao.pdf)
- Implementation: 13k lines of Rust. Open source as a Microsoft Research crate (`bf-tree`, versions 0.4.x-0.5.x on docs.rs). Version 0.5.3 adds CPR-style snapshots. The design docs say it only targets SSDs where parallel random 4 KB writes match sequential throughput — [docs.rs bf-tree](https://docs.rs/crate/bf-tree/0.5.3/source/README.md) [V-snippet]

**vmcache + exmap (Leis, Alhomssi, Ziegler, Loeck, Dietrich; SIGMOD 2023)** [V-text]
- Hardware: **AMD EPYC 7713, 64 cores / 128 HW threads; one 3.8 TB Samsung PM1733 NVMe** — [TUM PDF](https://www.cs.cit.tum.de/fileadmin/w00cfj/dis/papers/vmcache.pdf)
- In-memory runs use a 128 GB pool: random lookup with 100 M entries (about 20 GB), and TPC-C with 200 warehouses (about 40 GB). **Out-of-memory runs keep the 128 GB pool with 128 threads: random lookup with 5 B entries (about 1 TB), and TPC-C with 5000 warehouses (about 1 TB).** That puts memory/data at about 12.5% — [TUM PDF](https://www.cs.cit.tum.de/fileadmin/w00cfj/dis/papers/vmcache.pdf)
- Baselines: **LeanStore, WiredTiger (32 KB pages), LMDB (mmap)**. There are also microbenchmarks on Linux page allocation and TLB shootdown — [TUM PDF](https://www.cs.cit.tum.de/fileadmin/w00cfj/dis/papers/vmcache.pdf)
- Open source: github.com/viktorleis/vmcache and github.com/tuhhosg/exmap — [TUM PDF](https://www.cs.cit.tum.de/fileadmin/w00cfj/dis/papers/vmcache.pdf)

**2-Tree (Zhou, Yu, Graefe, Stonebraker; CIDR 2023)** [V-text]
- YCSB, **5 GB data set, 20 M records (8 B key + 248 B value)**, **1 GB memory budget (about 20%)**. Hotspot and Zipfian distributions (skew 0.7-0.9), plus range scans — [CIDR PDF](https://www.cidrdb.org/cidr2023/papers/p57-zhou.pdf)
- Hardware: a cloud VM with **16 vCPUs @2.3 GHz, 14.8 GB RAM**, and a local SSD at about 250 us read latency. **WAL disabled** to isolate buffer-pool memory utilization — [CIDR PDF](https://www.cidrdb.org/cidr2023/papers/p57-zhou.pdf)
- Baselines: LeanStore B+tree, RocksDB, and a reimplemented Anti-Caching. Code at github.com/zxjcarrot/2-Tree — [CIDR PDF](https://www.cidrdb.org/cidr2023/papers/p57-zhou.pdf)

**Tiered-Indexing: Optimizing Access Methods for Skew (Zhou, Hao, Yu, Stonebraker; VLDBJ 34, art. 45, 2025)** [V-snippet]
- Generalizes 2-Tree into a framework for buffer-managed structures, with record migration across tiers by hotness and optimistic lock coupling during migration. It reports throughput and memory-utilization gains over 1-tier and record-caching designs on **B+trees, hash tables, heap files and LSM-trees** under skew — [MIT DSpace](https://dspace.mit.edu/handle/1721.1/162344); [Springer](https://link.springer.com/10.1007/s00778-025-00928-6)
- The Springer full text was paywalled or redirected and DSpace was rate-limited (HTTP 429), so I could not extract hardware or dataset numbers (see Gaps).

**Spitfire (Zhou, Arulraj, Pavlo, Cohen; SIGMOD 2021, just before the window)** [V-snippet]
- A three-tier DRAM/NVM/SSD buffer manager. It is evaluated on real Optane PMMs rather than emulation, and it is multi-threaded. Both points are explicitly framed as fixes to Hymem, which was single-threaded and emulation-evaluated. It uses ML to adapt the migration policy. Code: github.com/zxjcarrot/spitfire — [CMU PDL](https://pdl.cmu.edu/PDL-FTP/NVM/spitfire_abs.shtml); [GitHub](https://github.com/zxjcarrot/spitfire)

**Learned indexes on disk** [V-snippet]
- Lan et al. ("Updatable Learned Indexes Meet Disk-Resident DBMS", 2023) port four updatable learned indexes to disk and find that **B+-tree remains robust across workloads**. LIPP is the only learned index that fetches fewer blocks than the B+-tree on lookup-only workloads — [arXiv 2305.01237](https://arxiv.org/pdf/2305.01237)
- SIGMOD 2024, "Making In-Memory Learned Indexes Efficient on Disk": keeps models in memory and leaves on disk — [Tsinghua PDF](https://people.iiis.tsinghua.edu.cn/~huanchen/publications/learned-index-disk-sigmod24.pdf)

### Inferences
- [I] Minimum credible setup for a 2025-2026 submission: one or more modern PCIe4/5 NVMe drives with O_DIRECT or io_uring, at least 32 threads with a scaling curve, data at least 10x larger than the DRAM budget, and at least one run of about 100 GB or more. vmcache's 1 TB sets the high bar for buffer-manager claims, and Bf-Tree's 6.4 GB / 2 GB shows that a modest size is accepted when the memory ratio is controlled.
- [I] For a frequency-biased placement claim, reviewers will expect skew sweeps (Uniform to Zipf 1.0+), shifting hot sets (YCSB "latest" or a moving hotspot), and memory-ratio sweeps (for example 5-50%). Both Bf-Tree and 2-Tree include skew sweeps.
- [I] None of the papers I read used real production traces (Twitter cache traces, Meta CacheLib, MSR). Synthetic YCSB/Zipf and TPC-C dominate. Adding real traces would be a differentiator, not a requirement.
- [I] Recovery or crash experiments were *not* required for acceptance in Bf-Tree or 2-Tree; logging was disabled for every system. A journal (TODS/VLDBJ) version is likely to face more scrutiny on durability, and at least a correctness argument plus a recovery-time measurement would strengthen it.

### Gaps
- Tiered-Indexing VLDBJ 2025: hardware, dataset sizes and thread counts were not verified (paywall, plus a 429 from DSpace).
- LeanStore (ICDE 2018) and Umbra (CIDR 2020) fall outside 2022-2026, and I did not re-read their evaluations.
- I found no 2022-2026 accepted paper in this space that uses Twitter, CacheLib or MSR traces. Twitter and CacheLib traces mostly appear in cache-system papers (OSDI/NSDI/FAST), which I did not search.
- Nothing was verified for IEEE TKDE or ACM TOS on this topic.

## Q2. How these papers framed novelty relative to prior structures

### Takeaway
Each accepted paper picks one named, concrete inefficiency in the prevailing design (page-granularity caching, hash-table translation cost, or hot/cold records mixed on one page), shows it with a thought experiment or microbenchmark, and fixes it with a single mechanism. It then positions itself as complementary to orthogonal techniques rather than replacing everything.

### Cited Findings
- **Bf-Tree** frames page-granular caching as the core inefficiency: when record size is far smaller than page size, B-trees waste memory caching cold records and suffer write amplification. Bw-Tree delta chains fix writes but hurt reads, and LSMs hurt scans. Its contribution is a **variable-length buffer pool of "mini-pages"**, and it claims to be the only system that performs well on point lookups, writes *and* scans. It explicitly calls LeanStore's techniques complementary — [PVLDB PDF](https://www.vldb.org/pvldb/vol17/p3442-hao.pdf) [V-text]
- **vmcache** frames itself against a design space of six buffer-manager designs (hash-table, pointer-swizzling, mmap, and others; Table 1). It claims to be the first to be fast both in memory and out of memory while supporting arbitrary graphs and variable page sizes, by using page tables and the TLB under DBMS control. Its second contribution, exmap, is a kernel module that fixes Linux TLB-shootdown and page-allocation bottlenecks — [TUM PDF](https://www.cs.cit.tum.de/fileadmin/w00cfj/dis/papers/vmcache.pdf) [V-text]
- **2-Tree** frames the problem as hot records scattered across pages, which makes block caching waste memory. Record caching only serves point lookups, and Anti-Caching uses too much metadata memory (54% in their run) and cannot scan efficiently. Its contribution is **two physical trees (hot and cold) plus a record-migration protocol**, applied generically to B+tree, LSM and Anti-Caching — [CIDR PDF](https://www.cidrdb.org/cidr2023/papers/p57-zhou.pdf) [V-text]
- **Tiered-Indexing (VLDBJ 2025)** is the journal generalization of 2-Tree. Its new material is generality across more structures (hash tables, heap files) and concurrency through optimistic lock coupling during migration — [MIT DSpace](https://dspace.mit.edu/handle/1721.1/162344) [V-snippet]
- **Spitfire** frames novelty as (1) a general migration-policy framework that subsumes the earlier three-tier policies (Hymem), (2) real-hardware multi-threaded evaluation, and (3) automatic policy tuning — [CMU PDL](https://pdl.cmu.edu/PDL-FTP/NVM/spitfire_abs.shtml) [V-snippet]

### Inferences
- [I] **Direct overlap risk.** "Frequency decides DRAM vs SSD placement at record granularity" is already well covered by 2-Tree/Tiered-Indexing (hot/cold record migration), Bf-Tree (mini-pages that cache hot records), Spitfire (migration policies) and Anti-Caching. A paper whose headline claim is "hot keys in DRAM, cold on SSD" will read as incremental.
- [I] **Narrowest defensible novelty.** The plausibly new element is *structural* placement: frequency-biased ranks (biased zip-zip trees, Gila-Goodrich-Tarjan WADS 2023) make hot keys shallow, so the top levels that are pinned in DRAM provably contain the high-weight keys. That gives (a) expected I/O per access bounded by an entropy-like term (a biased-search-tree style bound) with no separate migration table or hot tree, (b) strong history independence and unique representation, so the layout is canonical, which is useful for deduplicated or verifiable snapshots, and (c) a single structure that subsumes the "2-tree" split. The paper should be framed as "a provably weight-adaptive single index that eliminates explicit migration", compared head-to-head against 2-Tree/Tiered-Indexing and Bf-Tree.
- [I] Any claim must survive the comparison with Bf-Tree on scans and writes. Bf-Tree's selling point is doing well on all three operation types.

### Gaps
- I did not verify how the Tiered-Indexing paper itself describes its delta over the CIDR version.

## Q3. Do theory-plus-system papers (randomized or uniquely represented structures with proofs plus an engine) get accepted in TODS/VLDBJ?

### Takeaway
Randomized, history-independent external-memory structures are well established in theory venues: Golovin's B-treap (ICALP 2009) and B-skip-list (2010), Bender et al.'s history-independent external-memory skip list and cache-oblivious B-tree (PODS 2016), and Write-Optimized Skip Lists (PODS 2017). I found **no verified 2022-2026 TODS or VLDBJ paper** whose core contribution is a randomized or uniquely represented structure plus a storage engine. The theory lineage lives in PODS/ICALP/WADS, and the systems lineage in PVLDB/SIGMOD.

### Cited Findings
- Golovin's **B-treap**: the first uniquely represented external-memory B-tree analogue, with depth O(log_B n) and linear space w.h.p. It is "very complex to implement", which led to the simpler **B-skip-list** — [Springer ICALP 2009](https://link.springer.com/chapter/10.1007/978-3-642-02927-1_41); [arXiv 1005.0662](https://web3.arxiv.org/abs/1005.0662) [V-snippet]
- Bender et al., "Anti-Persistence on Persistent Storage: History-Independent Sparse Tables and Dictionaries" (PODS 2016, DOI 10.1145/2902251.2902276): a history-independent cache-oblivious B-tree and an external-memory skip list with optimal bounds w.h.p. — [Stony Brook record](https://researchconnect.stonybrook.edu/en/publications/anti-persistence-on-persistent-storage-history-independent-sparse/); [Williams PDF](https://www.cs.williams.edu/~shikha/hi-pma.pdf) [V-snippet]
- Bender et al., "Write-Optimized Skip Lists" (PODS 2017): a randomized external-memory skip list with write-optimized bounds — [NSF PAR](https://par.nsf.gov/biblio/10027800) [V-snippet]
- Gila, Goodrich, Tarjan, "Zip-zip Trees: Making Zip Trees More Balanced, Biased, Compact, or Persistent" (WADS 2023, LNCS 14079): rank pairs remove the small-key bias. The biased variant gives depth that depends on a key's weight relative to total weight. The trees are strongly history independent, and partial persistence costs O(n) extra space w.h.p. — [arXiv 2307.07660](https://arxiv.org/abs/2307.07660) [V-snippet]
- The TODS policy (2004 and 2007 editorials, Snodgrass) says added material must be substantive, "not just the addition of obvious proofs or a few more straightforward performance figures" — [SIGMOD Record Mar 2004](https://ulp.cs.arizona.edu/people/rts/pubs/SIGMODRecordMar04.pdf) [V-snippet]

### Inferences
- [I] TODS historically publishes theory-flavored data-structure papers, and PODS papers often get TODS/JACM versions. A "biased zip-zip tree on disk with I/O bounds plus an engine" fits TODS better than VLDBJ if the proofs are a central contribution: an expected-I/O bound under a frequency distribution, a concurrency or correctness argument, and a history-independence guarantee on disk.
- [I] The most realistic path is a PVLDB/SIGMOD paper with the engine and evaluation, followed by a TODS/VLDBJ extension with full proofs and extended experiments. Under TODS rules, proofs alone do not count as the required new material.
- [I] An alternative is a PODS paper on external-memory biased zip-zip trees (blocked ranks, I/O bounds), with the system kept for PVLDB.

### Gaps
- DBLP and the ACM DL blocked automated access (bot protection and 403), so I could not list the 2022-2026 TODS/VLDBJ issues to confirm the absence or presence of such papers. "None found" reflects search results, not an exhaustive scan.
- I found no evidence for CBTree or splay-based caches in recent Q1 storage venues; this was not searched in depth.

## Q4. Venue policies: TODS/VLDBJ on extensions and novelty; PVLDB/SIGMOD review norms; typical rejection reasons

### Takeaway
VLDBJ formally accepts extended PVLDB papers. TODS has historically required at least 30% new, substantive material, an explicit statement of the differences, and citation of the conference version; the conference reviewers may re-review. PVLDB requires public artifacts, and SIGMOD revisions will not be granted for "lack of novelty". Novelty therefore has to be clear in the first submission.

### Cited Findings
- PVLDB: "authors are encouraged to develop longer versions of PVLDB papers and submit them to traditional journal venues", and "extended versions of papers published in PVLDB may be considered for publication in VLDBJ". The VLDBJ Editors-in-Chief have formally agreed to this — [PVLDB Publication Policies](https://vldb.org/pvldb/general-information/publication-policies) [V-text]
- PVLDB originality rule: no prior publication longer than 4 pages, and overlap must be cited — [PVLDB Publication Policies](https://vldb.org/pvldb/general-information/publication-policies) [V-text]
- PVLDB Vol 19: categories are Regular (12 pp), EA&B (12 pp), Scalable Data Science (8 pp) and Vision (6 pp). **Authors are expected to submit code and data in a public archival repository**; personal web pages are not acceptable, and withheld artifacts need justification that must be resolved before acceptance. A paper rejected from the research track has a 12-month resubmission embargo — [PVLDB Vol 19 Submission](https://vldb.org/pvldb/volumes/19/submission) [V-text, via fetch summary]
- TODS: extensions need at least 30% new material, an explicit description of the differences, and citation of the prior papers. The reviewers include a subset of the original conference reviewers. New material must be content, not obvious proofs or extra figures — [SIGMOD Record Mar 2004](https://ulp.cs.arizona.edu/people/rts/pubs/SIGMODRecordMar04.pdf); [TODS editorial 2007](https://ulp.cs.arizona.edu/people/rts/pubs/TODS07.pdf) [V-snippet; these are 2004 and 2007 statements, and the current TODS page (dl.acm.org/journal/tods/author-guidelines) returned 403]
- SIGMOD 2025: revisions "will not be requested to address lack of technical depth or novelty". Revision requests can ask for comparisons to specific prior work and larger data. Length is 12 pages, no appendix — [SIGMOD 2025 CFP](https://sigmodconf.hosting.acm.org/2025/calls_papers_sigmod_research.shtml) [V-snippet]
- Reviewer guidance derived from SIGMOD 2016 asks reviewers to judge novelty, and whether datasets and experimental methods are appropriate or introduce bias — [ODIn ReviewWriting](https://git.odin.cse.buffalo.edu/ODIn/Website/wiki/ReviewWriting) [V-snippet]
- Precedent for the "weak baseline / unrealistic setup" critique: Spitfire's framing of Hymem as single-threaded and emulation-only shows that accepted papers attack predecessors on exactly these grounds — [CMU PDL](https://pdl.cmu.edu/PDL-FTP/NVM/spitfire_abs.shtml) [V-snippet]

### Inferences (typical rejection reasons for this project) [I]
1. **Incremental novelty.** "Frequency-aware DRAM/SSD placement" duplicates 2-Tree/Tiered-Indexing, Bf-Tree and Spitfire. Novelty must rest on the structural and provable mechanism, not on the placement idea.
2. **Weak baselines.** Comparing only against a home-grown B-tree or an in-memory treap will be rejected. The expected set is Bf-Tree, LeanStore (or vmcache), RocksDB, and 2-Tree (all open source); WiredTiger is optional. Pinned commits, as in Bf-Tree, are good practice.
3. **Small scale or unrealistic I/O.** Running through the OS page cache, without O_DIRECT or io_uring, on a laptop SSD, or with data that fits in RAM. Use at least a 10x data/memory ratio and ratio sweeps.
4. **No concurrency.** Every accepted paper reviewed here reports multi-thread scaling (16-128 threads). Randomized trees with rotation or zip/unzip restructuring are hard to make concurrent, so reviewers will probe latching and optimistic lock coupling.
5. **Limited operations.** Point-only results, with no scans or writes. Bf-Tree set the expectation of strong results on all three.
6. **No artifact.** PVLDB now expects a public archival repository.
7. **Theory not tied to the system.** Proofs that do not predict measured I/O. Show measured I/O per operation against the bound.

### Gaps
- Current (2025-2026) TODS and VLDBJ author-guideline pages could not be fetched (403/404). The 30% rule is from older TODS editorials and should be confirmed.
- No published reviewer comments for specific rejected papers in this space were found, so the rejection reasons above are inferred from guidelines and from how accepted papers positioned themselves against predecessors.

## Q5. Expected open-source baselines and availability

### Takeaway
All of the main baselines are publicly available: Bf-Tree (Rust crate from Microsoft Research), vmcache and exmap, 2-Tree, Spitfire, LeanStore, and RocksDB. A 2025-2026 submission without Bf-Tree and 2-Tree/Tiered-Indexing comparisons would have an obvious gap.

### Cited Findings
- Bf-Tree: the `bf-tree` crate on docs.rs (Microsoft Research, versions 0.4.x-0.5.4). Older versions require nightly Rust, and it is tested rigorously only on Linux — [docs.rs](https://docs.rs/crate/bf-tree/0.5.3/source/README.md) [V-snippet]
- vmcache: https://github.com/viktorleis/vmcache; exmap: https://github.com/tuhhosg/exmap — [vmcache PDF](https://www.cs.cit.tum.de/fileadmin/w00cfj/dis/papers/vmcache.pdf) [V-text]
- 2-Tree: https://github.com/zxjcarrot/2-Tree — [CIDR PDF](https://www.cidrdb.org/cidr2023/papers/p57-zhou.pdf) [V-text]
- Spitfire: https://github.com/zxjcarrot/spitfire — [search result](https://github.com/zxjcarrot/spitfire) [V-snippet]
- Bf-Tree's own baselines used RocksDB and LeanStore at pinned commits — [Bf-Tree PDF](https://www.vldb.org/pvldb/vol17/p3442-hao.pdf) [V-text]

### Inferences
- [I] The minimum baseline set for this project: **Bf-Tree, LeanStore or vmcache, RocksDB, and 2-Tree** (a Tiered-Indexing code release, if any, is unverified). WiredTiger is optional. A biased-BST or skip-list baseline (B-skip-list or B^epsilon-tree) would help isolate the effect of the randomized structure.
- [I] Bf-Tree is Rust and vmcache/LeanStore are C++, so a fair comparison needs the same I/O path (io_uring/O_DIRECT) and the same cache budget.

### Gaps
- I did not verify a code release for Tiered-Indexing (VLDBJ 2025), or the licenses and current maintenance status of LeanStore and 2-Tree.
