# Evaluation Standards for a Q1 Storage-Engine / Index Paper (VLDBJ, TODS, TKDE, TOS) — as of Dec 2026

Scope: what a journal reviewer will expect from the evaluation of a learned weight-biased zip-zip tree storage engine ("rank = tier": hot top in DRAM, cold subtrees in 4KB pages). The notes cover traces, tools, baselines, scale norms, journal policy and statistics. Items marked **[unverified]** come from background knowledge and were not confirmed against a source in this session.

---

## 1. Real traces and workloads: what exists, size, format, license, access

### Takeaway
Production cache and block traces are freely available under CC BY 4.0 and already converted to one binary format (`oracleGeneral`, zstd) in a public S3 bucket that libCacheSim reads directly. "No real traces" is no longer an acceptable gap. For an ordered index, the standard pairing is YCSB (A–F, Zipfian with theta 0.7–0.99, plus hotspot) for engine throughput and production KV traces (Twitter, Meta KV) for replaying hotness and tiering policy.

### Cited Findings
- **Twitter Twemcache traces (Yang et al., OSDI 2020):**
  - 54 in-memory cache clusters, collected March 2020, one week each.
  - 2.8 TB compressed, 14 TB uncompressed. Plain-text CSV with fields timestamp, anonymized key, key size, value size, client id, op (get/set/…/delete/incr…), TTL.
  - zstd-compressed and split into 1B-line files. Hosted at CMU PDL and SNIA (plus Baidu Pan).
  - License CC-BY-4.0.
  - Sources: [github.com/twitter/cache-trace](https://github.com/twitter/cache-trace); license confirmed via the GitHub API (CC-BY-4.0).
- **cacheMon/cache_dataset (curated index of open traces):**
  - Everything is mirrored in the AWS S3 bucket `cache-datasets` (index at s3.amazonaws.com/cache-datasets/index.html), zstd-compressed, readable by libCacheSim without decompression.
  - The curated collection is CC BY 4.0.
  - Source: [github.com/cacheMon/cache_dataset](https://github.com/cacheMon/cache_dataset)
- Per-dataset summary from that index ([cache_dataset](https://github.com/cacheMon/cache_dataset)):

  | Dataset | Type | Traces | Requests | Objects |
  |---|---|---|---|---|
  | Meta KV (CacheLib), 2022 | KV | 5 | 1,644M | 82M |
  | Twitter Twemcache, 2020 | KV | 54 clusters | 195,441M | 10,650M |
  | Meta CDN, 2023/2025 | object | 3 | 231M | — |
  | Wikimedia CDN, 2019 (2007 and 2016 versions also available) | object | 3 | 2,863M | — |
  | Tencent Photo CDN | object | 2 | 5,650M | — |
  | IBM Docker registry, 2018 | object | 7 | 38M | — |
  | Google synthetic I/O, ASPLOS 2024 | block | 3 | 115M | — |
  | Meta Storage / Tectonic, 2023 | block | 5 | 14M | — |
  | Tencent CBS, ATC 2020 | block | 4,030 | 33,690M | — |
  | Alibaba Block, IISWC 2020 | block | 1,000 | 19,676M | — |
  | CloudPhysics, FAST 2015 | block | 106 | 2,114M | — |
  | **MSR Cambridge, FAST 2008** | block | 13 | 410M | 74M |

  - Formats are text plus `oracleGeneral`. Original hosts include SNIA IOTTA for Twitter, Tencent, IBM and MSR.
- **Internal inconsistencies in the cache_dataset README:**
  - Meta CDN is listed as 3 traces in the table but described as one 2025 cluster plus three 2023 clusters.
  - Tencent Photo is dated 2018 in the table but described as collected in 2016.
  - Tencent CBS is listed as 4,030 traces in the table but described as 216 files.
  - Source: [cache_dataset](https://github.com/cacheMon/cache_dataset)
- **Kangaroo traces:** "Kangaroo" does not appear in the cache_dataset README. The Meta KV/CacheLib traces there are the closest open Meta KV data. The repo `saurabhkadekodi/kangaroo` was not found via the GitHub API. — [cache_dataset](https://github.com/cacheMon/cache_dataset)
- **YCSB:** The Java YCSB is Apache-2.0 and still maintained (last push Oct 2026). The C++ port `basicthinker/YCSB-C` is Apache-2.0, written in C, and was last pushed April 2021. — GitHub API on [brianfrankcooper/YCSB](https://github.com/brianfrankcooper/YCSB) and [basicthinker/YCSB-C](https://github.com/basicthinker/YCSB-C)
- **TPC-C via BenchBase:** `cmu-db/benchbase` is a Java multi-DBMS harness last pushed Dec 2025. The GitHub API reports its license as NOASSERTION (a non-standard license file). — [cmu-db/benchbase](https://github.com/cmu-db/benchbase)
- **TPC-C via LeanStore's own driver:** LeanStore ships a C++ TPC-C frontend, e.g. `--tpcc_warehouse_count=100 --dram_gib=240 --worker_threads=120 --run_for_seconds=60`. — [leanstore README (via 2-Tree repo)](https://github.com/zxjcarrot/2-Tree)

### Inferences
- **Best fit for "rank = tier":** Twitter and Meta KV traces have real keys, sizes and op mixes with temporal skew drift, which is exactly what a self-adjusting or learned tree claims to exploit. Use 5–10 Twitter clusters with diverse skew (the OSDI'20 paper characterizes them) plus Meta KV.
- **Using MSR, Alibaba and Tencent block traces:** These are block-level, so they suit the page-cache / buffer-pool tier only. Treat page IDs (LBA/4KB) as keys to evaluate the DRAM tier policy against S3-FIFO, SIEVE and OPT.
- **Eliminating hyper-parameter tuning bias:** Tune on a disjoint subset of traces (e.g., Twitter clusters 1–10) and report on held-out clusters and other sources.

### Gaps
- Exact SNIA IOTTA download terms (SNIA requires accepting a click-through) were not verified this session.
- TPC-E trace availability, LinkBench (Meta, Java, archived?), and the Wikipedia raw-trace license were not verified.
- The Kangaroo (SOSP 2021) trace release status is unknown.

---

## 2. Tools

### Takeaway
libCacheSim (C, Apache-2.0) is the standard simulator. It has Belady/OPT, S3-FIFO, SIEVE, LeCaR, CACHEUS, ARC, LIRS and W-TinyLFU built in and reads the open traces natively. It is the fastest way to answer "no OPT, no modern baselines." For engine-level runs, use YCSB-C or LeanStore's frontends, and db_bench for RocksDB.

### Cited Findings
- **libCacheSim:**
  - Algorithm names include `belady`, `beladysize` (oracle traces only), `s3fifo`, `sieve`, `lecar`, `cacheus`, `arc`, `lirs`, `wtinylfu`, plus LRU, Clock, 2Q, LHD, LRB, GLCache, CAR, CLOCK-PRO and others.
  - Formats: csv, txt, binary, `vscsi`, `twr`, `oracleGeneral`, `lcs`; zstd is read directly.
  - Core is C with C/C++/Python plugins; Python bindings via `pip install libcachesim`.
  - Apache-2.0, last pushed Dec 2026.
  - Source: [github.com/1a1a11a/libCacheSim](https://github.com/1a1a11a/libCacheSim)
- **CacheLib (Meta):** C++, Apache-2.0, actively maintained. — [github.com/facebook/CacheLib](https://github.com/facebook/CacheLib) (GitHub API)
- **SOSD (learned-index benchmark):** C++, GPL-3.0, last pushed April 2022. — [learnedsystems/SOSD](https://github.com/learnedsystems/SOSD) (GitHub API)

### Inferences
- **Two-level evaluation design:**
  - **Policy level:** libCacheSim on real traces. Plug the zip-zip-tree tiering decision in as a libCacheSim eviction plugin so it runs against OPT, S3-FIFO, SIEVE, LeCaR and CACHEUS on hundreds of traces. This mirrors the methodology of SIEVE and S3-FIFO.
  - **System level:** the C engine with real I/O against LeanStore, 2-Tree and RocksDB.
- **perf counters:**
  - Linux `perf stat -e cache-misses,LLC-load-misses,dTLB-load-misses,instructions,cycles` is the norm for in-memory index papers.
  - On Windows, the dev machine needs Linux (or WSL2 with caveats) for perf and O_DIRECT. **[unverified: WSL2 perf-counter support varies]**
- **db_bench:** RocksDB's db_bench is the de facto LSM harness. **[unverified: not fetched this session]**

### Gaps
- db_bench option details were not fetched.

---

## 3. Baselines (availability, language, license, C-callability)

### Takeaway
A reviewer will expect three things:
1. The direct prior art on record-level hot/cold tiering: 2-Tree / Tiered-Indexing, MIT, C++, code public.
2. A modern buffer-managed B-tree: LeanStore, MIT, C++.
3. At least one production engine: RocksDB, WiredTiger or LMDB.

For the in-memory tier, add the in-memory comparison set: ART, a cache-optimized B+tree such as TLX, and a learned index such as ALEX/LIPP/PGM. All are C++ headers or libraries, callable from C via a thin `extern "C"` shim.

### Cited Findings (GitHub API, queried 2026-12-08, unless noted)

| Repo | License (GitHub-detected) | Language | Last push | Notes |
|---|---|---|---|---|
| [zxjcarrot/2-Tree](https://github.com/zxjcarrot/2-Tree) | MIT | C++ | 2025-06 | README: "Tiered Indexing… generalization of 2-Tree"; contains 2B+tree, 2Hash, 2Heap and BiLSM-tree (RocksDB adapter); built on LeanStore |
| [leanstore/leanstore](https://github.com/leanstore/leanstore) | MIT | C++ | 2026-10 | MIT also stated on the [TUM page](https://www.cs.cit.tum.de/dis/research/leanstore) |
| [facebook/rocksdb](https://github.com/facebook/rocksdb) | API says GPL-2.0 | C++ | 2026-12 | **[unverified]** RocksDB is dual-licensed GPLv2 / Apache-2.0; has a C API (`rocksdb/c.h`) |
| [LMDB/lmdb](https://github.com/LMDB/lmdb) | none detected | C | 2026-10 | **[unverified]** OpenLDAP Public License; native C, B+tree, mmap |
| [wiredtiger/wiredtiger](https://github.com/wiredtiger/wiredtiger) | NOASSERTION | C | 2026-12 | **[unverified]** GPLv2/v3; native C API |
| [kohler/masstree-beta](https://github.com/kohler/masstree-beta) | NOASSERTION | C++ | 2023-10 | |
| [armon/libart](https://github.com/armon/libart) | NOASSERTION | C | 2022-03 | ART in plain C, directly linkable |
| [tlx/tlx](https://github.com/tlx/tlx) | BSL-1.0 | C++ | 2026-12 | `tlx::btree` is the maintained successor of STX |
| [bingmann/stx-btree](https://github.com/bingmann/stx-btree) | GPL-3.0 | C++ | 2023-04 | Superseded by TLX; avoid because of GPL |
| [microsoft/ALEX](https://github.com/microsoft/ALEX) | MIT | C++ | 2024-03 | |
| [gvinciguerra/PGM-index](https://github.com/gvinciguerra/PGM-index) | Apache-2.0 | C++ | 2024-11 | |
| [Jiacheng-WU/lipp](https://github.com/Jiacheng-WU/lipp) | MIT | C++ | 2022-02 | |

- LeanStore's YCSB frontend example: `--target_gib=10 --dram_gib=5 --worker_threads=120`. Sources disagree on whether the license is shown on GitHub; TUM and the Gitee mirror say MIT. — [leanstore GitHub](https://github.com/leanstore/leanstore), [TUM](https://www.cs.cit.tum.de/dis/research/leanstore)
- A third-party 2026 paper (Calico, arXiv 2604.00423) benchmarked LeanStore with a 128 GB pool for in-memory runs and 4 GB (YCSB-C) / 8 GB (TPC-C) pools for larger-than-memory runs. — [arXiv 2604.00423](https://arxiv.org/pdf/2604.00423) (via search snippet)

### Inferences
- **The comparison to win:** The closest competitor conceptually is 2-Tree/Tiered-Indexing, which also separates a hot in-memory top tree from a cold buffer-managed tree with record migration. Omitting it would likely be fatal at VLDBJ, since it was published there in 2025.
- **Algorithm-level comparison:** Also compare against "zip tree / splay tree + LeanStore buffer pool", which isolates the "rank = tier" contribution.
- **License hygiene:** GPL baselines (stx-btree, SOSD, WiredTiger) are fine to benchmark against but should not be linked into the released artifact if the team wants a permissive license.
- **Current baselines are too weak:** Zip tree, splay tree and sorted array are not credible competitors for a Q1 venue. Add at least ART, TLX B+tree, ALEX or LIPP, and a B-skip-list or Masstree for in-memory runs.

### Gaps
- Exact license text for LMDB, WiredTiger, Masstree, libart and benchbase was not read; the GitHub API returned "none/NOASSERTION".
- No official code was found for Umbra (closed) or Spitfire. **[unverified]**

---

## 4. What accepted papers report (scale, budgets, threads, metrics)

### Takeaway
The closest prior work uses modest data sizes (5–10 GB, 20M records) but always does the following:
- sweeps the memory budget or working-set size relative to the data
- uses YCSB with Zipf theta 0.7–0.99 and hotspot distributions
- uses real NVMe with O_DIRECT
- reports throughput and I/O counts against strong engine baselines

Learned-index and cache-policy papers instead win on breadth: 200M+ keys, or 1,000–6,000+ traces.

### Cited Findings
- **2-Tree (CIDR 2023; Zhou, Yu, Graefe, Stonebraker)** ([PDF](https://www.vldb.org/cidrdb/papers/2023/p57-zhou.pdf)):
  - "preliminary experiments with a single worker"
  - Baselines: LeanStore (B+tree), RocksDB (LSM), RocksDB with Row Cache (90% of budget to the row cache), and a reimplemented Anti-Caching
  - Workload: YCSB, 5 GB, 20M records, 8-byte key plus 248-byte payload
  - Distributions: hotspot (working set varied 0.1%–30% of the data) and Zipfian with skew 0.7–0.9
  - Memory budget 20% of the data set
  - Metric: throughput (op/s), log scale
  - Headline results: 2B+tree keeps a working set of up to 15% of the data in memory, versus about 1% for a B+tree; 1.54x throughput at Zipf 0.9 read-only
  - Code at github.com/zxjcarrot/2-Tree
- **Tiered-Indexing (VLDB Journal 34(4), 2025; Zhou, Hao, Yu, Stonebraker)** ([MIT DSpace](https://dspace.mit.edu/handle/1721.1/162344), [Springer](https://link.springer.com/10.1007/s00778-025-00928-6)):
  - Journal extension of 2-Tree, 24 pages
  - Generalizes to hash tables, heap files and LSM-trees
  - Adds optimistic lock coupling for concurrent migration, which is the new material beyond CIDR
  - Compares against 1-tier and record-caching designs
- **LeanStore (ICDE 2018, Leis et al.)** ([PDF](https://db.in.tum.de/~leis/papers/leanstore.pdf)):
  - Hardware: Xeon E5-2687W v3 (10 cores / 20 hardware threads), 64 GB RAM, 400 GB Intel DC P3700 NVMe
  - I/O: O_DIRECT, raw block device to avoid ext4 bottlenecks
  - In-memory TPC-C: 100 warehouses (about 10 GB), single-thread and scaling to 20 threads, versus BerkeleyDB 6.0, WiredTiger 2.9 and an in-memory B-tree; also compares to Shore-MT, Silo and FOEDUS numbers
  - Out-of-memory: TPC-C, plus a YCSB-C-like lookup micro-benchmark (5 GB data, 1 GB buffer pool, 20 threads, uniform and Zipf z = 1.25–2) reporting lookups/s **and I/Os per second**
  - Ablation of cooling-stage size (2–50%)
  - Ramp-up time after a cold start
- **LeanStore (PVLDB 2023, Haas and Leis):** over 1M TPC-C txn/s with a 400 GB buffer pool over a 4 TB data set; 100 GB data with a 10 GB pool for out-of-memory lookups. — [p2090-haas](https://vldb.org/pvldb/vol16/p2090-haas.pdf) (via search snippet)
- **SIEVE (NSDI 2024):**
  - 1,559 traces from 7 sources
  - Max miss-ratio reduction versus ARC 63.2%, but **mean only 1.5%**
  - Best of 9 algorithms on more than 45% of traces
  - Sources: [abstract](https://www.pdl.cmu.edu/ftp/Storage/nsdi24-SIEVE_abs.shtml), [PDF](https://junchengyang.com/publication/nsdi24-SIEVE.pdf), [artifact](https://github.com/Thesys-lab/NSDI24-SIEVE)
- **S3-FIFO (SOSP 2023):**
  - 12 algorithms, 6,594 production traces from 14 sources (block, KV, object)
  - Lowest mean miss ratio on 10 of 14 datasets
  - About 6x the throughput of optimized LRU at 16 threads
  - Source: [PDF](https://www.pdl.cmu.edu/PDL-FTP/Storage/FIFOqueues-SOSP23.pdf)

### Inferences
- **Small mean wins can pass if shown honestly:** The SIEVE paper's 1.5% mean gain over ARC was accepted because it was shown across 1,559 traces with distributions (CDFs of relative miss-ratio reduction), together with simplicity and throughput gains. A roughly 1-point win needs the same treatment: CDF across many real traces, OPT as a ceiling, and throughput or scalability benefits.
- **Recommended minimum blueprint for this engine:**
  1. **Data scale:** 10^8 keys (and ideally 10^9) at 8B key plus 8–248B payload, giving about 5–100 GB. Run on a Linux box with NVMe and O_DIRECT.
  2. **Memory budget sweep:** 1%, 2%, 5%, 10%, 20%, 50% and 100% of data size.
  3. **Workloads:** YCSB A–F; Zipf theta 0.5–0.99 and above 1; hotspot working sets 0.1–30%; shifting hotspots (to test adaptivity); real Twitter and Meta KV replays.
  4. **Threads:** 1 to the full core count. Single-thread-only work is acceptable for CIDR, not for VLDBJ.
  5. **Metrics:** throughput; p50/p99/p99.9/p99.99 latency; I/Os per operation (read and write); memory utilization (hot bytes per DRAM byte); write amplification; migration overhead; cold-start ramp-up; perf counters.
  6. **Ablations:** learned weight versus random priority (plain zip-zip); tier-cut policy; migration sampling rate.
  7. **Policy-level comparison:** OPT and S3-FIFO/SIEVE/LeCaR/CACHEUS on held-out traces.

### Gaps
- Exact Tiered-Indexing VLDBJ eval parameters (dataset size, thread count, hardware) could not be fetched; MIT DSpace returned HTTP 429.
- Scale numbers for learned-index journal papers from 2022–2026 (ALEX, LIPP, PGM, SOSD) were not verified this session. **[unverified]** SOSD uses 200M (and 800M) 64-bit-key datasets: books/amzn, fb, osm, wiki.
- Umbra and Spitfire eval details were not collected.

---

## 5. Journal expectations (scope, length, extension policy, artifacts, theory+systems fit)

### Takeaway
All four journals accept extended conference papers with "substantial" new material. 30% is the commonly cited threshold: stated explicitly by TKDE, and historically by TODS. VLDBJ publishes 20–30-page extensions; Tiered-Indexing is a 24-page extension of a 6-page CIDR paper. A theory+systems hybrid fits TODS and VLDBJ best, provided the systems evaluation is at the bar described above.

### Cited Findings
- **TKDE:** an extended conference paper may be submitted if it is not already in a journal and "contains significant new material over 30%". — [TKDE CFP (computer.org)](https://www.computer.org/digital-library/journals/tk/cfp-data-knowledge-empowered-genai)
- **IEEE policy more broadly:** requires only "substantial" differences at the editor's discretion, according to IEEE ComSoc. — [ComSoc](https://comsoc.org/publications/journals/ieee-tcom/information-authors/conference-vs-journal-papers)
- **TODS, historical guidance:** a 2004 editorial by Snodgrass states at least 30% new material, which "should be content material, not just the addition of obvious proofs or a few more straightforward performance figures". TODS publishes "major value-added extensions". Current wording was not retrieved; the TODS page returned 403. — [Snodgrass, SIGMOD Record 2004](https://ulp.cs.arizona.edu/people/rts/pubs/SIGMODRecordMar04.pdf)
- **VLDB Journal:** one issue per volume is devoted to selected VLDB conference papers. No explicit percentage was found, and the Springer guidelines page redirected to login. — [Springer journal 778](https://www.springer.com/778)
- **ACM TOS:** FAST fast-tracks selected papers to a TOS special section. FAST'26 long papers are limited to 13 pages and short papers to 7. — [FAST'24 CFP](https://www.usenix.org/node/286836), [FAST'26 presenter instructions](https://www.usenix.org/conference/fast26/instructions-presenters)
- **Precedent for a VLDBJ extension:** Tiered-Indexing (VLDBJ 2025, 24 pages) extended CIDR 2023 2-Tree with new structures (hash, heap, LSM) and concurrency (OLC). — [2-Tree repo citation](https://github.com/zxjcarrot/2-Tree)

### Inferences
- **Cover letter:** It should enumerate the new material, e.g., concurrency, a larger-than-memory engine, the real-trace study, and theory proofs. Per the Snodgrass wording, additional benchmark figures alone don't count.
- **Artifacts:** ACM badges (Artifacts Available / Evaluated–Functional / Reusable / Results Reproduced) apply to TODS and TOS. PVLDB has its own reproducibility track. The badging page returned 403 this session. Releasing the C engine plus scripts on Zenodo with a DOI is the low-cost norm.

### Gaps
- Current official text of the TODS, VLDBJ and TOS extension policies, page limits and artifact-badge requirements could not be fetched (403 or login redirects). Verify on [ACM badging](https://www.acm.org/publications/policies/artifact-review-and-badging-current) and the [VLDBJ Springer page](https://www.springer.com/778).

---

## 6. Statistical methodology norms

### Takeaway
Report variability (CIs or percentiles), use enough repetitions, check normality before using mean ± CI, and compare with statistically sound tests. Control the environment: pin threads and NUMA nodes, fix CPU frequency, disable turbo and SMT where relevant, warm up, and drop the page cache or use O_DIRECT.

### Cited Findings
- **Hoefler and Belli, SC15 "Scientific Benchmarking of Parallel Computing Systems":**
  - Surveyed 120 papers and found reporting lacking; only 2 reported confidence intervals.
  - Rule 5: report whether measurements are deterministic, and give CIs for nondeterministic data.
  - Rule 7: compare using non-overlapping CIs or ANOVA.
  - Warns against assuming normality without testing.
  - Sources: [abstract](https://evaluate.inf.usi.ch/node/366), [ISC'19 slides](https://www.cs.fsu.edu/~nre/nre-2019/presentations/01-Hoefler.isc19-nre19-neynote.pdf)
- **Engine practice:** LeanStore uses O_DIRECT on a raw block device for stable I/O performance and reports cold-start ramp-up separately. — [LeanStore ICDE'18](https://db.in.tum.de/~leis/papers/leanstore.pdf)

### Inferences
- **Protocol:**
  - At least 5, ideally 10, runs per configuration; report the median with a 95% bootstrap CI or min/max error bars.
  - Run for a fixed duration (e.g., 60 s, as in LeanStore's examples) after warm-up, discarding the warm-up.
  - Report latency percentiles from HDR histograms.
  - Use `numactl --cpunodebind/--membind`, the `performance` governor, and fixed seeds for workload generators.
- **Tuning discipline:** Tune on disjoint data or traces (see section 1). Report sensitivity sweeps for every hyper-parameter instead of only the best setting.
- **Timing:** Use C timing (rdtsc or clock_gettime) only. The criticized Python timing must be dropped entirely.

### Gaps
- "Benchmarking crimes" (van der Kouwe et al.) was not retrieved this session.
- No database-specific statistical-norms survey was found.
