# Cheap, approximate access-frequency / hotness tracking without per-read shared writes (for a weight-biased zip-zip tree)

Context: the engine's rank is r1 = Geometric(1/2) + floor(log2(f*n/W)). Today f is an exponentially decayed count updated on every lookup (exp2 plus a store to the node). That makes the tree about 2x slower than static weights (1014 vs 550 ns/lookup, zipf 0.99, 2^20 keys) and rules out lock-free reads. Primary sources were read where possible: Redis docs and antirez's blog, the TinyLFU arXiv full text, the Caffeine source and wiki, and the full texts of LeanStore ICDE'18, Siberia ICDE'13 and 2-Tree CIDR'23.

## 1. Sampled / Morris / logarithmic counters (Redis LFU), which give floor(log2 f) directly

### Takeaway
A Morris-style counter stores c ≈ log2(f). It increments with probability 2^-c (Redis uses a tunable 1/(c*factor+1)), so a hot node is written only O(log f) times over its life rather than f times. The counter value is the "power-of-two bucket" the rank formula needs. Redis has shipped this with lazy, timestamp-based decay since Redis 4.0. It is the closest match to this design.

### Cited Findings
- Morris counter (Robert Morris, Bell Labs, 1977; CACM 1978). Only the exponent is stored. It increments with probability 2^-c, implemented as "generate c random bits, increment only if all are 1". The estimate is unbiased but only an order-of-magnitude estimate. Philippe Flajolet gave the full analysis and named it "approximate counting" (BIT 25, 1985, pp. 113–134). — [Wikipedia: Approximate counting algorithm](https://en.wikipedia.org/wiki/Approximate_counting_algorithm)
- Redis LFU (since Redis 4.0) has 24 bits of per-object metadata: a 16-bit "last decrement time" (least significant bits of UNIX time in minutes) and an 8-bit logarithmic counter. — [antirez, "Random notes on improving the Redis LRU algorithm" / LFU post](http://antirez.com/news/109)
- Redis increment rule: `baseval = counter - LFU_INIT_VAL; p = 1.0/(baseval*lfu_log_factor+1); if (r < p) counter++;`. The counter saturates at 255. New keys start at 5 (LFU_INIT_VAL) so they are not evicted immediately. — [antirez](http://antirez.com/news/109)
- Redis decay is lazy. It is applied only when a key is sampled for eviction. If the last decrement was more than N minutes ago, the counter is halved when high or decremented by one when low. — [antirez](http://antirez.com/news/109). The official docs describe `lfu-decay-time` as "the amount of minutes a counter should be decayed, when sampled and found to be older than that value"; 0 means never decay. Defaults are `lfu-log-factor 10` and `lfu-decay-time 1`, which saturate "at, around, one million requests". — [Redis docs: Key eviction](https://redis.io/docs/latest/develop/reference/eviction/)
- Redis resolution table (counter value after N hits). Factor 0: 100 hits→104, 1000→255. Factor 1: 100→18, 1000→49, 100K→255. Factor 10: 100→10, 1000→18, 100K→142, 1M→255. Factor 100: 100→8, 1000→11, 100K→49, 1M→143, 10M→255. — [Redis docs](https://redis.io/docs/latest/develop/reference/eviction/)
- Redis uses Morris-type counters "to estimate the object access frequency using just a few bits per object, combined with a decay period". Eviction candidates are found by random sampling (`maxmemory-samples`, default 5) plus a candidate pool, not by maintaining an order. — [Redis docs](https://redis.io/docs/latest/develop/reference/eviction/)
- Probabilistic and contention-adaptive "statistics counters" for multicore were studied by Dice, Lev and Moir. Their counters are nonblocking, precise or probabilistic, and the probabilistic increment amount can depend on contention ("Scalable statistics counters", SPAA 2013, pp. 43–52, DOI 10.1145/2486159.2486182; a short version appeared at PPoPP 2013). I did not read the full text, so I have no ns/op numbers. — [ACM/unpaywall record](https://unpaywall.org/10.1145%2F2486159.2486182); [BibSLEIGH PPoPP entry](https://bibtex.github.io/PPoPP-2013-DiceLM.html); [Oracle patent EP2936311B1](https://patents.google.com/patent/EP2936311B1/en:Method)

### Inferences
- **Direct fit to the rank formula.** Store an 8-bit `lc` per node with lc ≈ floor(log2 f). Increment iff `(rng() & ((1u<<lc)-1)) == 0`, i.e., with probability 2^-lc. That is a thread-local xorshift, a mask and a compare: no exp2, no floating point, no division. The rank term floor(log2 f) becomes `lc` itself. "Weight crossed a power of two" is exactly the event "lc was incremented", and that is the only time a re-rank or rotation needs to be considered.
- **Write rate.** For a node with true count f, the expected number of stores over its lifetime is about log2 f, against f today. Under zipf 0.99 the hottest nodes sit near the root, where cache-line sharing between readers hurts most. They also have the largest lc, so the per-access store probability there is about 1/f, which is tiny. A key read 10^6 times is stored about 20 times. This alone should remove almost all hot-path writes in the learned mode. It still has to be verified by measurement.
- **Accuracy.** A base-2 Morris counter has large variance. By the standard result (Flajolet 1985; the exact formula is not verified in this session), the relative standard deviation is about 0.7 for base 2. That means floor(log2 f) can be off by ±1 fairly often. Options:
  - (a) Accept it. The rank already adds Geometric(1/2) noise, so ±1 on the deterministic part is of the same order as the existing randomness.
  - (b) Use a finer base, a = 2^(1/k). The counter then counts in 1/k-octaves, increments with probability a^-c, and the rank uses lc>>log2(k). Variance falls roughly in proportion to (a-1).
  - (c) Keep a small exact counter for the first few accesses, like Redis's LFU_INIT_VAL offset, and switch to probabilistic increments afterwards.
- **Concurrency.** The rare increment can be a relaxed atomic load/store (racy, lossy) or a CAS. Lost increments only bias the estimate slightly downward. Readers stay lock-free as long as the rotation triggered on an increment is done under the writer protocol (or deferred to a background thread; see §4).

### Gaps
- I found no published ns/op cost for a Redis-style LFU increment, and no measurement of Morris-counter accuracy at bucket granularity (P[floor(log2) estimate is correct]). Both need a microbenchmark.
- Dice/Lev/Moir full-text overhead numbers were not retrieved.

## 2. TinyLFU / W-TinyLFU, Count-Min with periodic halving, conservative update, Caffeine's implementation

### Takeaway
TinyLFU keeps an approximate frequency histogram for a "sample" of W accesses (about 10x the cache size in Caffeine). Every counter is halved when W increments have accumulated ("reset"), which gives cheap, power-of-two exponential aging. Caffeine's version is a 4-bit, depth-4 Count-Min sketch confined to one 64-byte line, but it is single-writer. Caffeine gets concurrency by buffering reads in lossy striped ring buffers and replaying them under a tryLock.

### Cited Findings
- Paper: Einziger, Friedman, Manes, "TinyLFU: A Highly Efficient Cache Admission Policy". arXiv 1512.00727 (Dec 2015); ACM TOS 2017. A shorter earlier version appeared at Euromicro PDP 2014. — [arXiv abstract](https://arxiv.org/abs/1512.00727)
- **Reset.** "Every time we add an item to the approximation sketch, we increment a counter. Once this counter reaches the sample size (W), we divide it and all other counters in the approximation sketch by 2." The only extra memory is one log(W)-bit counter. The paper proves that under a constant distribution E(h_i) = f_i·W just before each reset. — [TinyLFU full text](https://arxiv.org/pdf/1512.00727)
- **Truncation error.** Integer halving (3→1) introduces error, but the worst-case truncation error "converges to at most one point lower than the accurate rate". It is relatively smaller for larger samples. — [TinyLFU](https://arxiv.org/pdf/1512.00727)
- **Small counters.** Counters can be capped at W/C, where C is the cache size. With W/C = 8 they need only 3 bits. Without the cap, a 2K cache with a 16K sample would need 14-bit counters. — [TinyLFU](https://arxiv.org/pdf/1512.00727)
- **Doorkeeper.** A plain Bloom filter in front of the counters absorbs first-time and tail items, which get 1 bit. It is cleared on reset. In a zipf 0.9 example it cut memory by 89% versus a 10-sketch sliding-window strawman. — [TinyLFU](https://arxiv.org/pdf/1512.00727)
- **Conservative update** (minimal increment) is cited as a known accuracy booster for counting Bloom filters with positive increments (Einziger & Friedman ICNC 2015; Goyal & Daumé AAAI 2011). — [TinyLFU](https://arxiv.org/pdf/1512.00727)
- **Space and accuracy.** On YouTube traces TinyLFU used 0.57 bytes per sample element, about 5.13 bytes per cache entry. Caffeine's CM-sketch uses 8 bytes per cached entry with a sample of 10x the cache size (0.8 bytes per element). Doubling to 16 bytes per entry raised the hit ratio by only about 0.5%, so the approximation error is roughly 0.5%. — [TinyLFU](https://arxiv.org/pdf/1512.00727)
- **Caffeine `FrequencySketch`.** Counters are 4 bits (maximum 15) packed into `long[]`. Each item's 4 counters are confined to one 64-byte block ("the size of an L1 cache line"), one per 16-byte segment. Depth is 4. `sampleSize = 10 * maximum`. `reset()` halves every counter with `(x >>> 1) & 0x7777…` and corrects the size using the popcount of odd counters. The code notes "Loop unrolling improves throughput by 10m ops/s". There are no atomics or volatiles: it is not thread-safe by itself. — [Caffeine FrequencySketch.java](https://raw.githubusercontent.com/ben-manes/caffeine/master/caffeine/src/main/java/com/github/benmanes/caffeine/cache/FrequencySketch.java)
- **Caffeine concurrency design.** Reads are recorded into a striped ring buffer. The stripe is chosen by a thread-specific hash, and the number of stripes grows when contention is detected. The buffer "is allowed to be lossy". When it is full, a thread tryLocks to drain; if the lock is held, it returns immediately. Below 50% of capacity, accesses are generally not recorded at all, and the sketch is not even allocated. — [Caffeine wiki: Design](https://github.com/ben-manes/caffeine/wiki/Design)
- **Measured throughput** (100% reads; Xeon E5-2698B v3, 16 cores). Caffeine (bounded, with TinyLFU): 181.7M ops/s at 8 threads and 382.4M at 16. Unbounded ConcurrentHashMap v8: 560.4M at 8 threads and 1.171B at 16. Guava (default): 12.4M and 10.6M. So the full policy machinery costs about 3x relative to a raw hash map, but it still scales linearly. — [Caffeine wiki: Benchmarks](https://github.com/ben-manes/caffeine/wiki/Benchmarks)

### Inferences
- **TinyLFU's reset is exactly a power-of-two half-life measured in accesses, not wall time.** In the log domain (§1 counters), halving is just `lc -= 1`. That makes Morris counters and TinyLFU-style aging naturally compatible.
- **A separate CM sketch is less attractive here than a per-node counter.** The tree already has a node per key, so per-node metadata has no hash collisions and needs no extra cache line. A CM sketch touches another line on each access. CM is attractive only if the team wants frequencies for absent keys (admission) or wants to keep node lines entirely read-only.
- **The Caffeine pattern carries over directly.** Per-thread lossy ring buffers of node pointers, drained by whichever thread wins a tryLock or by a background thread, make the read path write only thread-local memory. The cost is staleness and lost samples, both acceptable for hotness.

### Gaps
- TinyLFU and Caffeine report no ns-per-increment figure. The 10M ops/s loop-unroll note is the only microbenchmark hint.
- The ACM TOS 2017 version was not separately checked. The arXiv full text was used.

## 3. CLOCK / reference bits, cooling (LeanStore), epochs, random sampling; Umbra

### Takeaway
LeanStore (ICDE 2018) does the opposite of per-access counting: hot accesses do nothing. Instead, a background or on-demand process speculatively "unswizzles" randomly chosen pages into a FIFO cooling stage (about 10% of the pool). Any access to a cooling page simply re-swizzles it, i.e., "proves" it is hot. Eviction protection uses global and per-thread epochs instead of pin counters, so accessed pages are never written for bookkeeping.

### Cited Findings
- Leis, Haubenschild, Kemper, Neumann, "LeanStore: In-Memory Data Management Beyond Main Memory", ICDE 2018. — [paper PDF](https://db.in.tum.de/~leis/papers/leanstore.pdf)
- LeanStore states that traditional policies like LRU or Second Chance "incur additional work for every page access" and that the metadata (LRU lists, Second Chance bits) "sometimes becomes a scalability bottleneck". — [LeanStore](https://db.in.tum.de/~leis/papers/leanstore.pdf)
- Mechanism: "speculatively unswizzle a page reference, but without immediately evicting the corresponding page". A fixed fraction ("e.g., 10% of the total pool size") is kept in the cooling state, where pages "have a chance to be swizzled" back. Candidates are picked randomly; if an inner page with swizzled children is picked, one of the children is chosen instead, again at random. The cooling stage is a FIFO queue plus a hash table, protected by a single latch, and "is only used when the free pages in the buffer pool are running out". — [LeanStore](https://db.in.tum.de/~leis/papers/leanstore.pdf)
- "Instead of preventing page eviction by incrementing per-page pinning counters, we use an epoch-based technique that avoids writing to each accessed page". There is one global epoch counter that grows periodically, plus per-thread local epochs. A page in the cooling stage is tagged with the global epoch at unswizzle time and may be evicted only once all threads' minimum epoch has passed it. Readers proceed without latches and validate via version counters (optimistic). — [LeanStore](https://db.in.tum.de/~leis/papers/leanstore.pdf)
- 2-Tree (CIDR 2023) uses a CLOCK variant for its in-memory hot tree. Each record has a reference bit set on access. On eviction, a clock hand sweeps via range scan, evicts records whose bit is off, and clears bits it passes. The whole protocol "adds 3 bits per hot record". — [Zhou et al., CIDR 2023](https://www.cidrdb.org/cidr2023/papers/p57-zhou.pdf)

### Inferences
- **Mapping to the zip-zip tree.** A CLOCK-style bit is still a write on access, but a conditional one: write only if the bit is 0 (`if (!node->ref) node->ref = 1;`). After the first touch per sweep, hot nodes are read-only. This "test before set" idea also applies to Morris counters, which are effectively "set only with probability 2^-c".
- **Cooling for demotion only.** A LeanStore-like approach suits demotion (detecting that a node became cold) more than promotion. A background thread could periodically decrement or "cool" random high-rank nodes. If a cooled node is accessed again, the reader observes the cool flag and re-promotes (one write, rare). Untouched nodes sink one rank level per cooling epoch. This gives exponential decay at zero cost to readers of genuinely hot nodes.

### Gaps
- Umbra (Neumann & Freitag, CIDR 2020): not fetched in this session. It is understood to reuse LeanStore-style pointer swizzling and replacement with variable-size pages, but that is unverified here, so no claim is made.
- LeanStore's paper does not isolate the cost of the replacement strategy in ns/op. Its claim is "little overhead in comparison with a pure in-memory system" on TPC-C and microbenchmarks.

## 4. Offline / background hot-cold classification (Siberia, Anti-Caching, 2-Tree, Tiered-Indexing)

### Takeaway
Hekaton's Siberia work shows that per-access LRU maintenance costs about 25% in a main-memory engine. Its alternative is sampled per-thread access logging followed by offline exponential smoothing; sampling 10% of accesses cost only about 2.5% accuracy while cutting log writes by 90%. 2-Tree and Tiered-Indexing use a sampling probability for promotion plus CLOCK bits for demotion.

### Cited Findings
- Levandoski, Larson, Stoica, "Identifying Hot and Cold Data in Main-Memory Databases", ICDE 2013 (Hekaton/Siberia). — [paper PDF](https://cs.adelaide.edu.au/~wei/sublinks/papers/10.1.2013ICDE.Identifying%20Hot%20and%20Cold%20Data%20in%20main-memory%20databases.pdf); [MSR page](https://www.microsoft.com/en-us/research/?p=163906)
- **Measured cost of per-access tracking.** Maintaining a doubly linked LRU queue gave "a 25% overhead for updating the LRU queue on every record access (lookup in a hash index)", and "the queue was not even thread-safe, so this is the minimal overhead possible". LRU-2 or ARC "would impose an even higher overhead, possibly costing as much as the record access itself". An LRU queue also costs 16 bytes per record. — [Siberia ICDE'13](https://cs.adelaide.edu.au/~wei/sublinks/papers/10.1.2013ICDE.Identifying%20Hot%20and%20Cold%20Data%20in%20main-memory%20databases.pdf)
- **Sampling.** Each worker thread "flip[s] a biased coin before starting a new query" and logs that query's accesses (or not) to log buffers. "Sampling 10% of the accesses reduces the accuracy by only 2.5%, which we consider a tolerable trade-off for reducing log buffer writes by 90%". — [Siberia](https://cs.adelaide.edu.au/~wei/sublinks/papers/10.1.2013ICDE.Identifying%20Hot%20and%20Cold%20Data%20in%20main-memory%20databases.pdf)
- **Estimator.** Exponential smoothing: est_r(t_n) = α·x_tn + (1−α)·est_r(t_{n−1}), where time is measured in record accesses grouped into time slices. To avoid touching every record each slice, the previous estimate is decayed lazily by (1−α)^(t_n − t_prev) when the record is next seen; this is the lazy-decay trick. The standard error is lower than LRU-2's (the figure uses α = 0.05). — [Siberia](https://cs.adelaide.edu.au/~wei/sublinks/papers/10.1.2013ICDE.Identifying%20Hot%20and%20Cold%20Data%20in%20main-memory%20databases.pdf)
- **Backward algorithm.** It scans the log in reverse and keeps upper and lower bounds per record. It drops records whose upper bound is below the k-th lower bound and stops early once the top-k set is fixed. It is faster and uses less space than the forward scan and parallelizes. The parallel backward version classifies 1M records from a log of 1B accesses in under a second. — [Siberia](https://cs.adelaide.edu.au/~wei/sublinks/papers/10.1.2013ICDE.Identifying%20Hot%20and%20Cold%20Data%20in%20main-memory%20databases.pdf)
- **2-Tree** (Zhou, Yu, Graefe, Stonebraker; CIDR 2023):
  - Promotion is "probabilistically deferred upward migration": only a sample of accesses to the cold tree move a record up, with sampling rate in (0,1]. This gives tunable scan and thrash resistance "with minimal memory and CPU overhead" and trades warm-up speed for resistance. The rate was hand-tuned.
  - Demotion uses CLOCK bits.
  - Results: 15x memory-utilization gain for B+tree and 20x for LSM on highly skewed workloads.
  - 2-Tree beats Anti-Caching by up to 4x (read-only) and 3.1x (update), because Anti-Caching's evicted-table metadata took 54% of the memory budget. Their Anti-Caching reimplementation also used "a similar sampling-based approach to reduce the maintenance overhead of the LRU list introduced in the original paper".
  
  — [2-Tree CIDR 2023](https://www.cidrdb.org/cidr2023/papers/p57-zhou.pdf)
- **Tiered-Indexing** (VLDB Journal 34, 45, 2025) generalizes 2-Tree to hash tables, heap files and LSM-trees with I/O-efficient record migration and optimistic lock coupling for concurrency during migration. This is from the search summary; the full text was not read. — [Springer](https://link.springer.com/10.1007/s00778-025-00928-6); [MIT DSpace](https://dspace.mit.edu/handle/1721.1/162344)
- **CBTree** (Afek, Kaplan, Korenfeld, Morrison, Tarjan; DISC 2012; Distributed Computing 27, 2014) is a counting-based self-adjusting BST. It moves frequently accessed nodes toward the root but rotates rarely (amortized o(1) per operation when m ≫ n, mostly near the leaves), "and therefore scales with concurrency". The access path for an item accessed c times in m operations is O(log(m/c)). This is the closest prior art to a weight-biased self-adjusting tree whose concurrency relies on rare restructuring. — [Princeton record](https://collaborate.princeton.edu/en/publications/cbtree-a-practical-concurrent-self-adjusting-search-tree/); [Springer journal](https://link.springer.com/doi/10.1007/s00446-014-0229-0)

### Inferences
- **The Siberia design maps cleanly onto the tree.** Each thread flips a cheap coin per lookup (for example, 1 in 16 via the low bits of a thread-local xorshift) and appends the node pointer or key to a thread-local log. A background "re-ranker" thread drains the logs, applies lazily decayed counts or Morris increments, and performs rank-changing rotations using the writer path. The read path then has zero shared writes. Siberia's data suggests 10% sampling costs only a few percent of estimation accuracy.
- **CBTree's O(log(m/c)) depth is the same bound the weight-biased zip-zip aims for.** Its concurrency argument (rare rotations) supports the plan of changing ranks only on power-of-two crossings.

### Gaps
- Original Anti-Caching paper (DeBrabant et al., VLDB 2013): its sampled-LRU rate and overhead numbers were not fetched.
- No paper found reports overhead of sampled logging in ns/lookup for an in-memory tree specifically.

## 5. Thread-local / per-core counters, batching, avoiding cache-line contention

### Takeaway
The common pattern across Caffeine, Siberia and LeanStore is the same three steps. Readers write only thread-local state (buffers, logs, local epochs). Shared state is updated in batches by one drainer that holds a try-lock. Loss and staleness are explicitly tolerated.

### Cited Findings
- Caffeine: striped, lossy MPSC ring buffers. Each thread hashes to a stripe, the stripe count grows on detected contention, a single drainer runs under a tryLock, and other threads never wait. — [Caffeine Design](https://github.com/ben-manes/caffeine/wiki/Design)
- Siberia: per-worker-thread log buffers with per-query sampling. — [Siberia](https://cs.adelaide.edu.au/~wei/sublinks/papers/10.1.2013ICDE.Identifying%20Hot%20and%20Cold%20Data%20in%20main-memory%20databases.pdf)
- LeanStore: per-thread local epochs plus a periodically advanced global epoch replace per-page pin counters, which "avoids writing to each accessed page". — [LeanStore](https://db.in.tum.de/~leis/papers/leanstore.pdf)
- Dice/Lev/Moir: contention-adaptive probabilistic counters, nonblocking. Abstract-level only. — [ACM record](https://unpaywall.org/10.1145%2F2486159.2486182)
- Caffeine keeps each key's sketch counters within one 64-byte cache line to bound memory traffic per increment. — [FrequencySketch.java](https://raw.githubusercontent.com/ben-manes/caffeine/master/caffeine/src/main/java/com/github/benmanes/caffeine/cache/FrequencySketch.java)

### Inferences
- **Global W (total decayed mass).** Do not keep it as a shared atomic incremented per lookup. Two options:
  - (a) Per-thread access counters summed when an epoch advances. This is sloppy-counter style; "sloppy counters" (Boyd-Wickizer et al., OSDI 2010) is not verified in this session.
  - (b) Derive W from the epoch definition itself. If an epoch is "2^k accesses" and all counts are halved per epoch, the steady-state W is about 2·2^k, a constant. The n/W term then becomes a constant offset.
- **The rank offset may cancel.** If ranks are compared only relative to each other, a constant offset applied to every node leaves the tree shape essentially unchanged, apart from floor() rounding at bucket edges. So floor(log2(f·n/W)) can likely be replaced by `lc − global_shift`, clamped at 0, or even just `lc`. This needs checking against the team's proof/analysis of zip-zip depth bounds.

### Gaps
- Flat combining (Hendler et al., SPAA 2010) and per-core sloppy counters were not fetched; no numbers are given for them.

## 6. Cheap exponential decay: lazy decay, integer shifts, epochs, power-of-two half-lives

### Takeaway
Every production scheme found avoids exp() on the hot path. Redis halves or decrements lazily based on a stored coarse timestamp. TinyLFU halves the whole table every W accesses with one shift-and-mask per word. Siberia decays lazily by (1−α)^Δt only when a record is next seen. With log-domain (Morris) counters, a halving is just a decrement.

### Cited Findings
- Redis: per-key 16-bit minute timestamp of the last decrement; decay is applied only when the key is sampled. — [antirez](http://antirez.com/news/109); [Redis docs](https://redis.io/docs/latest/develop/reference/eviction/)
- TinyLFU/Caffeine: a global halving every W = 10×capacity increments, implemented as `(word >>> 1) & 0x7777…` over the table. Truncation error is at most about 1. — [FrequencySketch.java](https://raw.githubusercontent.com/ben-manes/caffeine/master/caffeine/src/main/java/com/github/benmanes/caffeine/cache/FrequencySketch.java); [TinyLFU](https://arxiv.org/pdf/1512.00727)
- Siberia: lazy decay (1−α)^(t_n − t_prev) on next observation, with time counted in accesses/slices. — [Siberia](https://cs.adelaide.edu.au/~wei/sublinks/papers/10.1.2013ICDE.Identifying%20Hot%20and%20Cold%20Data%20in%20main-memory%20databases.pdf)
- LeanStore: global epoch counter advanced periodically, with per-thread epochs. — [LeanStore](https://db.in.tum.de/~leis/papers/leanstore.pdf)

### Inferences
Proposed concrete scheme for the zip-zip tree, synthesized from the above:
- **Global state.** A 32-bit `E`, incremented by a background thread or by the epoch owner every 2^k sampled accesses. One epoch is one half-life, a power of two in accesses.
- **Per node.** An 8-bit `lc` (log2 count) and an 8-bit `e` (epoch of last update, mod 256).
  - Effective log-count: `lc_eff = lc − min(lc, E − e)`. Each elapsed half-life subtracts 1 in the log domain, which is the same as halving f. There is no exp2, no lookup table and no store on read.
- **Lookup.**
  1. Compute `lc_eff`.
  2. With probability 2^-lc_eff (mask test on a thread-local RNG), CAS `{lc, e} ← {lc_eff + 1, E}`.
  3. If `lc_eff+1` is a new rank bucket, enqueue the node for re-ranking by the writer/background thread.
  
  Expected stores per lookup are about 1/f for a hot node.
- **Finer decay.** If a half-life of one epoch is too coarse, use 1/k-octave counters (base 2^(1/k)) and subtract k per epoch. Alternatively, a 256-entry table can map Δepoch to a decrement.
- **Re-ranking cost.** Because ranks change only on lc increments or decay crossings, and lc changes O(log f) times per key, rotation work is bounded the same way as CBTree's "rare rotations".
- **Demotion of untouched nodes.** Do it lazily: when a writer or background sweeper visits a node, it applies `lc_eff` and re-ranks. Otherwise a stale high rank only costs a little extra depth for other keys until the node is next touched. A LeanStore- or CLOCK-like background sweep over random nodes can bound that staleness.

### Gaps
- No primary source measured ns/op for lazy log-domain decay versus exp2. A microbenchmark is needed. The expectation that it is a few integer ops (around 1 ns) is an inference.

## 7. Quantitative overhead summary (what was actually reported)

### Takeaway
Hard numbers are scarce. The best are:
- Siberia: per-access LRU costs 25%; 10% sampling loses 2.5% accuracy and removes 90% of log writes.
- Caffeine: about 182M/382M reads/s at 8/16 threads with TinyLFU and lossy buffers, versus 560M/1.17B for a raw ConcurrentHashMap.
- TinyLFU: about 0.5% hit-ratio loss at 8 bytes/entry.
- Redis: about 1M hits to saturate an 8-bit counter at the default factor.

### Cited Findings
- 25% overhead from per-access (non-thread-safe) LRU queue updates in a Hekaton prototype; 10% sampling → −2.5% accuracy, −90% log writes; sub-second classification of 1M records from a 1B-access log. — [Siberia ICDE'13](https://cs.adelaide.edu.au/~wei/sublinks/papers/10.1.2013ICDE.Identifying%20Hot%20and%20Cold%20Data%20in%20main-memory%20databases.pdf)
- Caffeine read-only: 181,703,298 ops/s at 8 threads and 382,355,194 at 16, versus ConcurrentHashMap v8 at 560,367,163 and 1,171,389,095, and Guava (default) at 12,434,655 and 10,647,238. Hardware: Xeon E5-2698B v3, 16 cores. — [Caffeine Benchmarks](https://github.com/ben-manes/caffeine/wiki/Benchmarks)
- TinyLFU at 8 bytes/entry (sample 10x cache) gives about 0.5% approximation error in hit ratio; the approximation error is invisible down to about 1.25 bytes per sample item on zipf 0.9. — [TinyLFU](https://arxiv.org/pdf/1512.00727)
- 2-Tree: 3 bits per hot record; up to 15x/20x memory-utilization gains; beats a sampled-LRU Anti-Caching by up to 4x. — [2-Tree](https://www.cidrdb.org/cidr2023/papers/p57-zhou.pdf)
- The engine's own measurement (project context, not external): learned mode 1014 ns versus 550 ns static, and the static version scales 7x on 8 threads.

### Inferences — recommendation for the zip-zip tree
1. **First choice: log-domain Morris counter per node with lazy epoch decay.** This is Redis LFU adapted with power-of-two epochs measured in accesses (§6).
   - Read path: a load of `lc` and `e`, an integer subtraction, and a thread-local RNG mask test.
   - Stores happen with probability about 2^-lc, which is negligible for hot nodes.
   - It yields floor(log2 f) natively and makes "crossed a power of two" an explicit event.
   - Expected learned-mode cost should approach the static-weight path. That is an inference to be benchmarked against the 550 ns baseline.
2. **If any shared write on reads is unacceptable** (for example, to keep node cache lines strictly read-only for scaling), use Siberia/Caffeine-style sampled thread-local logs. Sample 1/8 to 1/16 of lookups and drain them in a background thread that owns all count and rank updates, using either Morris counters or a 4-bit CM sketch with TinyLFU halving. This mirrors the Caffeine design, which keeps about a third of raw-hashmap throughput while scaling linearly.
3. **Drop W from the hot path.** With fixed-length epochs and halving, total mass is near-constant, so the n/W term is a global offset. Compute it in the background, or drop it if the depth analysis allows.
4. **Use CLOCK or LeanStore-style cooling only for demotion sweeps,** not as the primary estimator, because they give recency bits rather than log-frequency.
5. **Avoid per-access exact exponential decay (the current design), per-access LRU-style lists, and a shared CM sketch updated by all threads.** Siberia measured 25% overhead even for a non-thread-safe LRU queue.

### Gaps
- No source directly measures Morris-counter or TinyLFU increment cost in ns on modern x86. Umbra-specific numbers, the original Anti-Caching overheads, and flat-combining numbers were not retrieved.
