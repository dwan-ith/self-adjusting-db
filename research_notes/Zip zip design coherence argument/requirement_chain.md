# Requirement chain of the szz/szx storage-engine design: forced by "one index whose rank decides tier", or assembled ad hoc?

Scope: only the project's own files. Every citation is to a repo-relative path under `C:/Users/aacer/Documents/self-adjusting-db/`, written as `path:line`. "Measured" means a number in `engine/results/*` or quoted in `docs/q1_critical_analysis.md` (abbreviated **q1**). `docs/szz_theory.md` = **theory**; `docs/prior_art_szx.md` = **prior-art**; `reports/Zip zip tree storage novelty map.md` = **novelty-map**; `reports/Zip zip engine weakness fixes.md` = **fixes-report**. The `engine/` tree is untracked in git (git status shows `?? engine/`), so there is no commit history for it; historical order comes from the docs plus file modification times (listed in Q2).

---

## Q1. For each component: what forces it, the reviewer's standard alternative, and what concretely breaks if the alternative is substituted

### Takeaway
Three links are logically forced by "rank decides tier": heap-ordered ranks (they make the hot set ancestor-closed, Lemma 2), rank-band blocking with the hot class offset above every cold band (it keeps the residency boundary on whole nodes), and an online frequency estimate that does not write cold pages. Pinning, the hot-key array, and the TinyLFU machinery follow from those under a hard DRAM budget. The other parts were added for different reasons. Hash-derived ranks are needed for determinism, not for recovery correctness. The node store (variable extents, mapping table, shadow checkpoints, WAL) is ordinary engineering that the B+-tree baseline shares. The doorkeeper, reset window, hysteresis and GCLOCK weights patch losses that were measured. The zip-zip r2 tie-break disappeared from the engine altogether, and so did the depth bias.

### Cited Findings

#### Requirement graph (summary table)

| # | Component | Forced by | Reviewer's standard alternative | What breaks if substituted | Classification |
|---|---|---|---|---|---|
| 1 | Geometric, heap-ordered rank (zip-zip r1); ties = array order | Goal: tier = "level ≥ Λ" must be an ancestor-closed top subtree (Lemma 2) | B+-tree splits; or plain treap priorities | B+-tree: records only in leaves, so no record-level "top" exists and hot records need a second structure (2-Tree). Treap with *hashed* priority: works equally (r2 is gone anyway). Uniform priority cannot be banded into nodes of mean size B without a log transform | Forced (heap order + geometric distribution); "zip-zip" pair itself NOT used in the engine |
| 2 | Blocking by rank band into multi-key nodes | Disk I/O granularity; measured pointer-chasing cost; and boundary must fall on node boundaries | Binary node-per-record tree; top-α blocks (Safavi–Seybold) | Binary: 25–28 node visits/lookup, 3–5× slower than B+-tree; top-α blocks: a straddling block per path breaks node-granular pinning | Forced (engineering + tier boundary) |
| 3 | Hot bit on top of rank; `level ≥ HOT_BASE` pinned; ancestor closure | Goal itself | "level ≥ T" on the geometric+bias rank (probabilistic membership) | Measured: lost to 2-Tree at every budget; in-record counters cost 0.28–0.34 write I/O per lookup | Forced; its current form is a patch that followed a measured loss |
| 4 | Hash-seeded geometric ranks → canonical shape → shape never logged | Claimed: logical-only redo. Actually: determinism / history independence | Random ranks stored in records, or a B+-tree with shadow checkpoints + logical redo | Recovery stays *correct* with either alternative. What is lost: a node partition that is a function of (K, H') alone, the ability to validate `geo == hash(key)`, and strong HI | Not forced by tier; engineering/aesthetic. Project's own prior-art check concedes this |
| 5 | Morris counters, count-min sketch, doorkeeper, decay epochs, victim sampling, hysteresis | Learned rank needs a frequency estimate; cold pages must not be written on reads; DRAM budget is hard | Exact per-record counters; LRU/CLOCK recency; exact min-heap of hot counts | Measured: in-record counters cost 0.3–0.6 write I/O/lookup; sketch 2× capacity wide caused 0.14–0.45 migrations/op on read-only YCSB-C | Partly forced (sketch in DRAM); doorkeeper/window/hysteresis = patches for measured churn |
| 6 | Node store: variable extents, mapping table, GCLOCK, pinned residency, shadow checkpoints, WAL | Variable node size (Lemma 4) → extents → indirection; pinning ← rank = tier; GCLOCK ← measured eviction of inner nodes | Fixed 4 KB pages + overflow chains; in-place writes + ARIES physiological log; plain CLOCK/LRU | Fixed pages: geometric node sizes overflow; no mapping table: a relocated node forces parent rewrites up to the root under shadow paging; plain CLOCK: measured uniform 1.65 reads/op vs 1.15–1.55 with GCLOCK | Mostly engineering; pinning forced; GCLOCK = patch |
| 7 | szx: leaf band, key-only inner levels, per-leaf hot tier, density-aware admission | Measured losses of szz (uniform 1.6×, hotspot 8×, 2.6× routing DRAM, 2–4× bytes/read) | — (szx *is* the reviewer's alternative: Bf-Tree) | szx drops rank = tier: hot records sit beside their leaf, and inner levels are cached, not pinned | Patch; breaks the chain |
| 8 | Concurrency: readers never restructure; one writer; zip/unzip on one path | Single-path restructuring of zip trees | OLC/latch coupling | Not implemented. Current code restructures *inside* `szz_get` | Designed, unbuilt |

#### Component 1: zip-zip rank pairs vs treap priorities vs B+-tree splits
- The thesis depends on heap order: "a parent's rank pair is at least its child's ... **The set `{x : r1(x) ≥ τ}` is closed under taking ancestors.**" — q1:94-96.
- The in-memory prototype has a real rank pair: `make_rank` returns `(r1 << 32) | x->r2` (`engine/src/zipzip.c:43`) and `((r1 + x->bias) << 32) | x->r2` for learned mode (`engine/src/zipzip.c:46`). r2 is drawn from the RNG, `x->r2 = (uint32_t)(splitmix64(&t->rng) >> 32)` (`engine/src/zipzip.c:300`), so it is not reproducible from the key.
- Measured benefit of the pair over a single rank (binary, in-memory): "about 8–9% fewer nodes visited on every workload (25.2 vs 27.5 on uniform)" — q1:170. The table: zip 27.52 vs zip-zip 25.19 visits on uniform — q1:136.
- **Blocking erases r2.** bzz: "The node set depends only on (keys, r1) — never on r2" (`engine/include/bzz.h:11-12`). The theory note says: "Equal-level ties inside a node are array order, so no secondary rank is needed" (`docs/szz_theory.md:12`). The fixes report says the same: "inside band nodes ties become array order" (fixes-report:82).
- **The disk engine has no r2 and no bias.** The szz per-record metadata is `typedef struct { uint64_t geo : 6, hot : 1, spare : 1, lc : 8, ep : 16, hidx : 32; } zmeta;` (`engine/src/szz.c:15`). The level is `g < lb ? 0 : 1 + (g - lb)/band`, plus `HOT_BASE` if hot (`engine/src/szz.c:153-157`). q1 §6.1 confirms "Rank = (hot bit, geo)" (q1:286). The header comment `szz.h:5` still says "Rank = (hot bit, geo + bias)", which is **stale**: there is no bias field in `zmeta`.
- The novelty map concedes the point about the rank: "szz's rank is a hot bit (two classes) layered on a hash geometric rank, not log-frequency biasing. It is a 'self-adjusting zip-zip tree' only in a coarse sense." (novelty-map:23).
- Why not a B+-tree: q1 says 2-Tree "uses **two** indexes plus a migration protocol, and that is our opening" (q1:83). The theory says "A page cache cannot do this, because a hot record drags its whole 4 KB page in with it. 2-Tree gets record-granular residency too, but it needs a second structure plus a migration protocol" (`docs/szz_theory.md:30`).
- The q1 answer to the treap question: ranks fit in O(log log n) bits, insert/delete are "rotation-free single-path zip/unzip", and the structure is "strongly history independent for fixed ranks" (q1:103).

#### Component 2: blocking by rank band
- Measured motivation: "**Pointer chasing dominates wall-clock time.** ... Even with the oracle, the biased tree is 1.4–3.9× slower than the array ... That makes **Phase 2 (blocking into cache-line nodes)** a requirement, not an optimization." (q1:176).
- After blocking: "The binary trees were 3–5× slower than a B+-tree. The blocked zip-zip tree is 1.25–1.54× slower, and with oracle weights it **beats the B+-tree on zipf 1.2**" (q1:194). Visits per lookup were 4.27–4.32 (bzz) vs 5 (B+-tree) (q1:188-191); the binary tree needed 25–28 (q1:136-145).
- The tier link: "If τ is a multiple of b, then {r1 ≥ τ} is exactly a union of whole band nodes, so the **DRAM/page boundary stays ancestor-closed by construction**" (fixes-report:29). Option B, top-α blocks, has "Up to one straddling block per path" (fixes-report:34).
- In code the hot class is not "τ a multiple of b". It is a separate level offset: `#define HOT_BASE 32` (`engine/src/szz.c:9`) plus `l + (m->hot ? HOT_BASE : 0)` (`engine/src/szz.c:156`). Hot and cold keys therefore can never share a node. `szz_validate` checks `(level >= HOT_BASE) == ns_is_resident_pinned` for every node (`engine/src/szz.c:735`).
- Split and merge are the blocked unzip and zip: `split` recurses into one child, `CHILD(x)[i]` (`engine/src/szz.c:218-241`). `merge` recurses down the facing spines (`engine/src/szz.c:243-269`).
- Cost of blocking by geometric bands: "its key count is geometric with mean ≤ B − 1 ... The node a search *lands on* is size-biased ... mean about 2B. A node has a **variable byte size** with an exponential tail" (`docs/szz_theory.md:45-47`).

#### Component 3: rank = tier (hot bit, HOT_BASE pinning, ancestor closure)
- Lemma 2: "Levels strictly decrease along every root-to-leaf path. Hence the nodes with level `≥ Λ` form a connected top subtree. These nodes contain exactly the hot records and no cold record." (`docs/szz_theory.md:26`).
- Code paths that are correct **only because of** ancestor closure:
  - `hot_meta` finds a hot key by descending and returns NULL at the first cold node: `if (H(xb)->level < HOT_BASE) return NULL;` (`engine/src/szz.c:361-371`). This is how victim sampling reads hot counters without touching cold pages (`engine/src/szz.c:378-384`).
  - `rebuild_hot` rebuilds the hot-key array after open by walking only the hot top: `if (H(x)->level < HOT_BASE) return;` (`engine/src/szz.c:596-604`).
  - Pinning on creation and on fix: `if (level >= HOT_BASE) ns_set_resident(db->ns, id, true);` (`engine/src/szz.c:121`). Also `if (H(x)->level >= HOT_BASE && !ns_is_resident_pinned(...)) ns_set_resident(...)` (`engine/src/szz.c:111`).
- Migration is a re-rank: `move_tier` = `erase_meta` (zip) and then `insert_meta` (unzip) with a flipped hot bit (`engine/src/szz.c:346-358`).
- **Measured failure that shaped it** (probabilistic membership): "The first version used tier = {level ≥ T} ... That makes DRAM membership *proportional sampling* rather than top-k ... It lost to 2-Tree at every budget ... The fix is the **hot class**: rank = (hot bit, geo + bias)." (q1:234). At zipf 0.99, `rt_plain` read 0.696/0.637/0.550/0.471/0.371 per lookup against twotree_best 0.410/0.366/0.295/0.253/0.224, and `rt_hot_learned` read 0.399/0.329/0.284/0.225/0.206 (budgets 1/2/5/10/20%) (`engine/results/sim_tier_zipf0.99.txt`).
- Second measured fix: "**Rank the hot class on the counter, not on the depth bias.** ... Before the fix, 2¹⁶ zipf 0.99 at 20% read 0.33; after it, 0.23." (q1:235).
- Claimed payoff (corollary, "the hot tier is also the cold index"): "The cold search depth depends on the gap `G_x`, not on `n` ... Measured at 2^18 keys with a 5% budget, szz's cold tree averaged 21 keys per node with `B = 128`." (`docs/szz_theory.md:43`). The novelty map calls this "the most distinctive idea in the project" (novelty-map:17).

#### Component 4: hash-derived ranks → canonical shape → logical-only redo
- Code: `geo_of` computes `mix(key ^ db->cfg.seed)` and counts trailing ones, with the comment "deterministic, so never logged" (`engine/src/szz.c:146-152`). The seed is persisted in the checkpoint meta (`engine/src/szz.c:631, 700`). `szz_validate` checks `META(x)[i].geo != geo_of(db, k)` (`engine/src/szz.c:741`) and `level_for(...) != H(x)->level` (`engine/src/szz.c:740`).
- Note that the engine still **stores** the hash-derived geo in every record (`zmeta.geo : 6`, `engine/src/szz.c:15`). The hash makes it reproducible. It does not make it free.
- The WAL is logical only: `enum { WAL_PUT = 1, WAL_DEL = 2 };` (`engine/include/wal.h:18`). The record format is `[u32 len][u32 crc][u64 lsn][u8 op][u64 key][payload]` (`engine/include/wal.h:4`). Migrations are never logged: `logged()` is called only from `szz_put`/`szz_del` (`engine/src/szz.c:513-555`), not from `move_tier`.
- Theory claim: "Replaying the log after the last checkpoint rebuilds a tree that is again canonical for the recovered `(K, H')`" and "**The hot set is a hint, not state.**" (`docs/szz_theory.md:22-23`).
- Contradicting/qualifying source (the project's own): "**Log-only recovery with no structure-change logging.** | Any engine with shadow-paged checkpoints plus logical redo gets this, including our own B+-tree baseline (`dbt`) ... **Not a distinguishing property:** the canonical shape is not what enables it." (`docs/prior_art_szx.md:11`). Q3 has the detail.

#### Component 5: online frequency learning
- Forcing requirement: "**Counters must not live in cold records.** An in-record counter on a cold key dirties its page on every increment, costing 0.3–0.6 write I/O per lookup without sampling ... The fix is a **decayed count-min sketch of Morris counters in DRAM for cold keys**, TinyLFU-style." (q1:236). Simulated `rt_learned` write I/O at zipf 0.99 was 0.338/0.336/0.326/0.316/0.284 (`engine/results/sim_tier_zipf0.99.txt`).
- Morris counters were forced by measured per-lookup cost: "**The learned mode costs time.** It is 1.8–2× slower than the oracle ... because of `exp2` plus a write to the node's counter on every lookup." (q1:177). "Counter sampling cut lookup writes from 75–100% (binary learned) to 3–12%" (q1:195). The fixes report gives the design rationale: "**an increment is exactly a power-of-two crossing**, so the counter write and the rerank decision become the same rare event" (fixes-report:43).
- Code: hot keys count in their own record (a DRAM write only), `if (m->hot) { ... ns_dirty(db->ns, x); ... return; /* DRAM write only */ }`. Cold keys go through the doorkeeper and then the sketch (`engine/src/szz.c:476-489`). The Morris increment threshold is `incr_thr[c] = 2^(-c/4)·2^64` (`engine/src/szz.c:582-587`, `res_shift = 2` at `engine/src/szz.c:620`). Epoch decay subtracts `(epoch - ep) << res_shift` lazily (`engine/src/szz.c:158-161, 168-189`).
- Doorkeeper, window and hysteresis were forced by a **measured** failure in the real engine: "**Admission churn (fixed).** The cold sketch was 2× the hot capacity wide. With a million cold keys it saturated, every estimate looked hot, and szz migrated **0.14–0.45 records per operation**, even on read-only YCSB-C ... YCSB-C writes fell from **0.123 to 0.043 per op** at 5%" (q1:314). Raw data: `real_matrix.csv` row szz ycsb-c 5% writes_per_op 0.1228, migrations 46031; `fix2.csv` row szz ycsb-c 5% writes 0.0427, migrations 14000.
- The code comment ties hysteresis to the migration bound: "beat the victim by half a doubling, so near-ties do not swap back and forth (each swap rewrites cold nodes, Thm 5)" (`engine/src/szz.c:386-388`).
- Victim sampling: 8 random hot keys, each read through `hot_meta` (`engine/src/szz.c:11, 378-384`). Victim sampling replaces an exact ordered priority structure over hot counts. That structure would need an update on every hot access.
- Window = 10 × capacity: "default decay window = 10 x capacity accesses (TinyLFU's sample size)" (`engine/src/szz.c:675-680`).
- The online half-life selector (Hedge over half-lives) **exists only in the simulator**: "The online half-life selector (§5.7) exists only in the simulator. The real engine uses TinyLFU's fixed window instead." (q1:346).

#### Component 6: node store
- Variable-size extents and a mapping table: "Variable-size nodes (Umbra-style), stored as extents of 4 KB blocks. A mapping table node id -> current extent, so a node can move on disk without touching its parent (Bw-tree-style indirection)." (`engine/include/nstore.h:5-7`). Each node costs `sizeof(ns_entry) + sizeof(uint16_t)` of DRAM (`engine/src/nstore.c:589`), with `ns_entry` commented as "32 bytes: the per-node DRAM cost" (`engine/include/nstore.h:37`). q1 gives 34 B per node (q1:284).
- Shadow paging makes indirection necessary: `write_node` never overwrites the checkpoint extent and allocates a fresh one whenever `cur_blk == ck_blk` or the size changed (`engine/src/nstore.c:234-252`). A checkpoint writes the dirty nodes, then the mapping table plus caller meta, then flips one of two superblocks (`engine/src/nstore.c:425-477`).
- GCLOCK came from a measured failure: "**Big nodes defeat CLOCK (partly fixed).** ... a miss reads **7–24 KB**, so a 5.8 MB cache holds only ~300 nodes. The clock hand then laps in ~100 ops, and inner nodes used every ~65 ops get evicted. The fix is GCLOCK ... with weight 7 for inner levels, which took uniform from 1.65 to 1.15–1.55 reads/op. The B+-tree's inner pages are only 0.35% of its data, so it never had this problem." (q1:315). Code: `if (lv && lv < HOT_BASE) ns_fix_w(db->ns, id, 7)` (`engine/src/szz.c:104-108`) and the GCLOCK ref count (`engine/src/nstore.c:124-129, 285-296`).
- Pinned residency is the physical form of rank = tier: `ns_set_resident` (`engine/include/nstore.h:65`), with pinned bytes charged to the same budget (`engine/include/nstore.h:8-9`).
- WAL and checkpoint are the **same stack** for every engine: "Disk B+-tree | `engine/src/dbt.c` | 4 KB nodes, leaf chaining, the same node store, log and checkpoints" (q1:287). `dbt` replays the WAL after the checkpoint LSN (`engine/src/dbt.c:75-76, 89-93`).
- Unreclaimed cost: "Shadow paging grows the working file during a run (szz 174 → 403 MB, B+-tree 200 → 323 MB). Not yet reclaimed by compaction." (q1:345).

#### Component 7: the szx redesign
- Measured losses that motivated it: "Inner levels hold whole records (structural, not fixed). A B+-tree's routing levels hold keys and pointers (≈ 0.44 B of DRAM per record). szz's inner levels hold real records with their values (≈ 1.16 B per record at b = 7, about **2.6×**)." (q1:316). In code, every szz node slot carries key (8 B) + zmeta (8 B) + child (4 B) + value: `nbytes = 8 + cap*16 + (cap+1)*4 + cap*vsize` (`engine/src/szz.c:56-58`).
- Leaf band (in szz) was **measured and rejected**: "A narrower leaf band (`leaf_band`) makes leaves smaller (−35–50% bytes per read). But it moves more records into level 1 and raises level-1 misses, so it does not pay off." (q1:316). Raw data: `fix1.csv` szz ycsb-c 5% read 0.5638 r/op at 6940 B against 0.6525 r/op at 4357 B, and uniform 1.7994 at 29431 B against 1.8523 at 13986 B. The code option is `leaf_band` (`engine/include/szz.h:33-35`, `engine/src/szz.c:153-157`).
- What q1 prescribed: "Making it general requires two things that are not built: B+-style **key-only inner levels** (with values only in leaves or the hot tier) and **size-capped nodes**." (q1:335).
- szx design: "Inner nodes hold KEYS ONLY ... Every record lives in exactly one leaf ... A hot record is a CLEAN COPY kept in DRAM at the frontier of its leaf (addressed by the leaf's id, found by the same root-to-leaf descent)" (`engine/include/szx.h:8-20`). The density test admits a record "only if it is at least kappa times hotter than the average record of its leaf" (`engine/include/szx.h:23-27`).
- Code: `level_of` depends on the key hash only. It has **no hot bit** (`engine/src/szx.c:151-157`). Inner nodes get GCLOCK weight 7 and are **not pinned** (`engine/src/szx.c:101-108`). Hot copies live in a hash map from leaf id to bucket (`engine/src/szx.c:22-25, 166-211`), reached via `descend` and then `hm_get` (`engine/src/szx.c:669-689`). The density test is `if (kappa_q >= 0 && n > 1 && c + lg4(n) <= cl + kappa_q) reject` (`engine/src/szx.c:431-434`).
- Measured szx results:
  - At 5%, from `szx1.csv`: YCSB-C 0.4254 reads/op (2604 B) at κ=2. Uniform 1.03 (κ=2) and 0.997 (κ=8). Hotspot 0.38 (κ=2), 0.39 (κ=4), 0.124–0.168 (κ=8).
  - Comparison rows in `fix2.csv` (a **different run**): B+-tree YCSB-C 0.5861, uniform 0.9786, hotspot 0.1045; szz YCSB-C 0.5318, uniform 1.548, hotspot 0.8676.
  - At 2%, from `szx_matrix.csv`: szx YCSB-C 0.738 vs B+-tree 1.026 vs 2-Tree 0.868. szx YCSB-D 0.545 vs B+-tree 0.592.
- Self-assessment: "In szx, rank no longer decides tier: hot records live beside their leaf, not at the top of the tree." (novelty-map:21). "As designed, szx is a re-derivation of Bf-Tree plus older density ideas." (`docs/prior_art_szx.md:15`).

#### Component 8: concurrency
- Status: "Concurrency | Not built. Design: readers never restructure (migrations queue to one writer); thread-safe node store with per-thread pin lists and latch-free hits." (q1:344).
- The code contradicts "readers never restructure". `szz_get` calls `access_key` (`engine/src/szz.c:502`). That calls `try_admit` (`engine/src/szz.c:488`), which calls `move_tier` synchronously, i.e. erase plus insert, zip plus unzip (`engine/src/szz.c:373-394`). `szz_get` also calls `tick`, which can call `rebalance_hot` → `demote_weakest` → `move_tier` (`engine/src/szz.c:449-460, 401-429`). A hot-key read also dirties its node (`engine/src/szz.c:482`). szx likewise promotes and demotes inside `szx_get` (`engine/src/szx.c:686, 395-410`).
- The only concurrency measurements are in-memory binary-tree reads: "Lock-free biased zip-zip reads scale 7.3× from 1 to 8 threads and beat the splay tree by **12×** at 8 threads" (q1:173; table q1:160-165). These measure `zipzip.c`, not szz.

### Inferences
- **Forced chain (sound):** goal "rank decides tier" → (a) heap order on levels, which is required for Lemma 2's ancestor closure and used by `hot_meta`/`rebuild_hot` → (b) a hot class offset above all cold levels. Probabilistic membership lost when it was measured, so top-k needs a deterministic class → (c) blocking by level, with the hot class at a disjoint level range so that pinning is per node, not per record inside a mixed node → (d) a frequency estimate that does not live in cold records. Otherwise reads write cold pages, which was measured → (e) bounded, hysteretic admission, because every promotion rewrites O(log_B|G|) cold nodes (Thm 5). Each of (a)–(e) is backed by a code path or a measured result.
- **Not forced by the goal:**
  - The zip-zip *pair*. r2 is gone in the engine, so a hashed treap/skip-list level would do the same job. The name "zip-zip" describes the binary prototype, not szz.
  - Hash-derived ranks. Random ranks stored in records would keep recovery correct (Q3). The hash buys determinism and validation.
  - Shadow paging, the WAL and the mapping table. These are shared with dbt.
  - The variable-size extents. They are forced by *geometric* blocking (Lemma 4), not by the tier goal, and size-capped nodes were proposed but never built.
- **Patches for measured losses:** the doorkeeper, 10×-capacity window, victim hysteresis and floor_est (churn), GCLOCK weight 7 (big nodes), ranking the hot class on the counter rather than the bias (large budgets could not fill), the hot class itself (probabilistic membership), the in-DRAM sketch (cold-page writes), Morris counters (per-lookup writes), and the hill-climbed hot share, which was measured as "changed nothing" (q1:317).
- **A component that was dropped silently:** the biased depth rank (`bias`). It is present in `zipzip.c:46` and `bzz.h:37`. It is absent from szz's `zmeta`. So szz no longer has "frequency sets depth" in general. It has only two classes, and the depth benefit for hot keys comes from them sitting in the pinned top.

### Gaps
- Which band width the real-engine measurements used cannot be confirmed from code. q1:315-316 and theory:47 say b = 7. `bench_real.c:363` passes `band = 5`, but `szz_open` overrides it from the checkpoint meta (`szz.c:631`), and the load phase reads `SZZ_BAND` from the environment (`bench_real.c:313`). The CSVs do not record the band.
- Computed bytes per read from the CSVs: szz ≈ 12.9 KB (8661.2 B / 0.669 reads at 2% YCSB-A) and ≈ 18.4 KB (28488 / 1.548, 5% uniform, `fix2.csv`), against the B+-tree's 4.1 KB. The theory note's "7–9 KB at b = 7" (theory:47) does not match these rows. The q1 range "7–24 KB" (q1:315) does.
- No experiment in the results isolates "hashed vs random ranks" or "zip-zip pair vs single rank" in the blocked/disk engine.

---

## Q2. Historical order of components, and every design change triggered by a measured failure

### Takeaway
The design grew by repeated measurement and fix, not from a single derivation. The order was: Python zip-tree cache, then the binary zip-zip/biased/learned prototype, the blocked tree with Morris counters, the I/O simulation (hot class and cold sketch, then the half-life selector), the real disk engine (nstore/WAL/szz/dbt/2-Tree), the admission-churn and GCLOCK fixes, the trace runs, and finally szx. At least eleven changes are explicitly attributed to a measured failure.

### Cited Findings
- **Order from file modification times** (`ls -l engine/src engine/include engine/results`):
  - 2026-12-08 19:45–20:40: `splay.c`, `bench_lookup*.csv`, `bench_concurrent_rep*.csv`, `zipzip.c/h`, `btree.c/h`.
  - 2026-12-09 01:11–01:29: `sim_smoke.csv`, `bench_lookup_v3.csv`, `sim_tier_<workload>.csv`.
  - 2026-12-09 13:46–14:00: `bzz.h/.c`, `sim_tier_ada{1024,4096}_*`.
  - 2026-12-09 14:20–15:00: `wal.c/h`, `dbt.h`, `smoke*.csv`, `tune*.csv`.
  - 2026-12-09 23:12: `real_matrix.csv`.
  - 2026-12-10 00:06–00:37: `fix1.csv`, `szz.h`, `dbt.c`, `nstore.c/h`, `szz.c`, `fix2.csv`.
  - 2026-12-11 19:48: `real_traces.*`.
  - 2026-12-11 20:15: `szx.c/h`, `szx1.csv`, `dbg.csv`.
  - 2026-12-12 16:27: `szx_matrix.csv`.
  
  Last-modified times give a lower bound on when a file last changed, not when it was created. bzz.h/c were modified after the sim runs.
- **Stage 0, the Python repo:** "Every tree in `src/cache/zip_zip_tree.py` is a single-rank **zip tree**" (q1:13). The tree was used as an LFU priority queue: "A binary heap or an O(1) LFU bucket list picks exactly the same victims" (q1:44).
- **Stage 1, the binary prototype** (`zipzip.c`): "Real zip-zip tree: rank pair (r1, r2) ... **no hash map**, so every lookup searches the tree" (q1:114).
- **Measured change 1, relative bias:** "The first learned bias used *absolute* frequency, so a hot key ... got stuck at depth 8 ... the bias must be **relative**: `⌊log₂(f·n/W)⌋`" (q1:124).
- **Measured change 2, blocking:** "Pointer chasing dominates wall-clock time ... Phase 2 ... a requirement, not an optimization" (q1:176). This led to bzz (q1:116, 188-196).
- **Measured change 3, Morris counters and sampling:** "learned mode costs time ... `exp2` plus a write ... on every lookup" (q1:177). Counter sampling cut lookup writes to 3–12% (q1:195).
- **Measured change 4, half-life:** "No single half-life wins" (q1:178). Uniform restructure rose 2.0 → 68.7% at n/16 (q1:153). This led to the Hedge selector in simulation only (q1:238-272).
- **Measured change 5, probabilistic membership → hot class** (q1:234; `sim_tier_zipf0.99.txt` rt_plain vs rt_hot_learned).
- **Measured change 6, hot class ranked on the counter, not the bias** (q1:235).
- **Measured change 7, counters out of cold records → DRAM count-min sketch** (q1:236).
- **Measured change 8, selector scoring:** "the first version gave each expert its own frequency sketch ... That scoring was biased ... Miniature simulation enforces the same capacity on every expert" (q1:249).
- **Measured change 9, admission churn → TinyLFU doorkeeper, 10× window, hysteresis.** YCSB-C writes went 0.123 → 0.043/op (q1:314). `real_matrix.csv`: 0.1228; `fix2.csv`: 0.0427.
- **Measured change 10, big nodes defeat CLOCK → GCLOCK weight 7.** Uniform went 1.65 → 1.15–1.55 reads/op (q1:315).
- **Measured non-change 11, leaf band tried and rejected** (q1:316; `fix1.csv` rows 2–7). Hill-climbed hot share tried: "changed nothing measurable" (q1:317; `fix2.csv` rows with "(ada)").
- **Measured change 12, szx key-only inner levels and per-leaf tier.** These responded to "Refuted, or not shown: szz does **not** beat a B+-tree with a good buffer pool in general" (q1:331-334), and to the 2.6× routing-DRAM finding (q1:316).
- **Measured change 13, density test.** This addressed the clustered-hotspot loss. `szx1.csv`: hotspot 0.38 reads/op at κ=2 vs 0.124–0.168 at κ=8. The code comment explains why leaf heat counts hot hits too: "or promotions would cascade through a leaf" (`engine/src/szx.c:414-416`).
- **Real traces** (`engine/results/real_traces.txt`, 2% DRAM):
  - szz beat the B+-tree on twitter_017 (0.421 vs 1.162 reads/op; 12433 vs 7263 ops/s) and twitter_024 (0.451 vs 0.964).
  - It roughly tied on twitter_052 (1.004 vs 1.058) but had lower throughput there (4786 vs 8205 ops/s).
  - It lost on meta_kv1 (0.657 vs 0.559 reads/op; 5654 vs 14210 ops/s).
  - The meta_kv1 2-Tree line is missing from the file.

### Inferences
- The forced links in Q1 (heap order, hot class, sketch outside cold records) were each *found* by measurement rather than derived up front. The hot class in particular replaced the original "level ≥ T" idea after that idea lost. The chain is coherent *in hindsight*. Historically it was empirical.
- The fixes cluster in two places: the admission/learning path (changes 3–9) and node size/layout (changes 2, 10–12). Node layout is exactly where szx abandoned rank = tier.

### Gaps
- No commit history exists for `engine/`, so ordering inside a single day (e.g. bzz vs the first sim runs) rests only on mtimes and doc narrative.
- `dbg.csv`, `smoke*.csv`, `tune*.csv` were not inspected in detail. They may record intermediate tuning not narrated in the docs.

---

## Q3. What canonical shape buys for recovery that dbt (B+-tree + shadow checkpoints + logical redo) does not already get

### Takeaway
For crash *correctness* and log *volume* it buys nothing. dbt uses the same nstore shadow checkpoints and the same put/delete WAL (`dbt.c:75-76, 89-93`), and the project's own prior-art note says so. What it does buy is narrower: (1) the replayed node partition is a deterministic function of (K, H'), independent of operation order or history; (2) the structural validator can check every node's level against the key hash; (3) hot-set migrations need no logging, but 2-Tree and dbt do not log their cache/hot-store moves either. Canonicity also has a cost: "hot set is a hint" holds only because szz checkpoints the hot bit inside node pages.

### Cited Findings
- Same stack: dbt is "disk B+-tree baseline on the same node store, redo log and checkpoints as szz" (`engine/include/dbt.h:2-3`). dbt replays after the checkpoint LSN (`engine/src/dbt.c:75-76`) and checkpoints through `ns_checkpoint` (`engine/src/dbt.c:89-93`).
- What makes logical redo possible: the shadow checkpoint guarantees that "After a crash the last committed checkpoint is always intact; the caller replays its redo log on top." (`engine/include/nstore.h:12-16`). Pages written between checkpoints go to fresh extents and never overwrite checkpointed ones (`engine/src/nstore.c:237-240`), so the recovered image is a consistent, search-correct tree for any structure.
- The project's verdict: "**Log-only recovery with no structure-change logging.** | Any engine with shadow-paged checkpoints plus logical redo gets this, including our own B+-tree baseline (`dbt`) ... **Not a distinguishing property:** the canonical shape is not what enables it." (`docs/prior_art_szx.md:11`). The novelty map adds: "Lomet et al. state the real precondition: logical redo needs a search-correct structure at redo time ... and a shadow-paged checkpoint already supplies one. What canonical shape adds is determinism: the replayed node partition is a function of (K, H), and the hot set becomes a hint rather than state." (novelty-map:25).
- The theory's own consequence 3 is scoped honestly: "**Strong history independence (with respect to the layout of keys into nodes).** ... Node *ids* and disk addresses still depend on history." (`docs/szz_theory.md:24`).
- How H' arises in code: the hot bit is part of `zmeta` in checkpointed node pages (`engine/src/szz.c:15`). On open, `rebuild_hot` rebuilds the hot-key array from the pinned top (`engine/src/szz.c:640, 596-604`). Replayed puts insert keys cold (`zmeta m = {0}`, `engine/src/szz.c:536-538`), and `access_key` is skipped during replay (`engine/src/szz.c:529`).
- What the B+-tree lacks (theory claim): "**Lemma 1 (canonical form).** For a fixed hash, `T(K)` is a function of the pair `(K, H)` alone." (`docs/szz_theory.md:16`). A B+-tree's leaf boundaries depend on insertion order and split policy. dbt also does "no merge on delete" (`engine/include/dbt.h:4`), so its shape depends on history.
- szx is weaker still. The record tier is not checkpointed at all. `szx_checkpoint` writes dirty hot copies back into their leaves (`engine/src/szx.c:905-926`), and `szx_open` starts with an empty frontier map (`engine/src/szx.c:822-867`). So in szx the hot set is not even a hint across restarts. It is lost.
- Recovery tests: "`test_szz` crashes the engine twice, once with checkpoint plus log and once with log only" (`docs/szz_theory.md:23`). In the process-kill test, "Six rounds ... Every round had **0 lost or wrong acknowledged keys**" (q1:294). q1:292 states that the crash tests pass for szz and dbt alike ("Tests | `engine/tests/test_{nstore,szz,dbt,crash}.c` ... All pass").
- Learned ranks and HI: "learned ranks encode access history, so the tree is history-independent only *given* the ranks" (fixes-report:23). In szz, H is learned, so the shape is HI only given H.

### Inferences
- **Precise statement of what canonicity buys (honest version):**
  1. *Determinism:* two szz instances with equal (K, H, seed) have identical node partitions. dbt does not. This matters for bit-identical replicas, structural diff and verifiable layouts. prior-art:21 and novelty-map:42 propose these as a different paper.
  2. *Cheap self-checking:* the level of every key is recomputable (`szz.c:740-741`), so corruption or bugs in split/merge are detectable without a log.
  3. *Fragmentation is reversible:* "Demotion zips the halves back together, and by Lemma 1 the node partition returns to exactly what it would be had the key never been hot" (`docs/szz_theory.md:57`). A B+-tree has no analogous guarantee after delete-without-merge.
- **What it does not buy:** a smaller log (both log only put/delete), any change to correctness, recovery time (both replay the same records onto a checkpoint), or checkpoint write volume (migrations dirty nodes that `ns_checkpoint` must write anyway, `nstore.c:426-430`).
- **Hash-derived vs random ranks:** with random ranks stored in records, a replayed insert would draw a new rank. The tree would stay heap-ordered and correct, but the post-recovery shape would differ from a never-crashed run. So the hash is needed for determinism (1), not for correctness.
- **The hot set as a hint:** this is not unique to canonicity. 2-Tree's hot store is also rebuilt from data written at checkpoint ("Hot records are written out at each checkpoint", `engine/include/dbt.h:8-9`), and its post-checkpoint promotions are likewise not logged.

### Gaps
- Recovery *time* was not measured for any engine (the novelty map notes "a journal version should add recovery time", novelty-map:58). Any claimed recovery advantage is therefore unquantified.
- No replica/diff experiment exists that would exercise determinism.

---

## Q4. Where szx breaks the chain, and what a hybrid restoring rank = tier over key-only inner levels would look like (from the code)

### Takeaway
szx breaks the chain at the link "rank decides tier". Its rank (`level_of`) is a pure key hash with no hot bit. Inner nodes are cached (GCLOCK weight 7), not pinned. The DRAM record tier is a side hash map from leaf id to bucket, decided by TinyLFU plus a density test. Rank still decides *structure* (canonical separators), but not *tier*. A hybrid would put back a hot class: hot keys become separators at `HOT_BASE + level`, held in pinned inner nodes that store key and value, while cold inner nodes stay key-only. From szx's own invariants this forces a leaf split at every hot key, and it needs the density test to avoid the clustered-hotspot failure. It is untested.

### Cited Findings
- The break, in code:
  - szx levels: `return (uint8_t)(g < lb ? 0 : 1 + (g - lb) / db->cfg.band);`, with no frequency input (`engine/src/szx.c:151-157`). Compare szz's `+ (m->hot ? HOT_BASE : 0)` (`engine/src/szz.c:156`).
  - szx `fx` sets weight `ISLEAF(r) ? 1 : 7` and never calls `ns_set_resident` (`engine/src/szx.c:101-108`).
  - Tier membership: `promote` inserts into `hm` keyed by leaf id (`engine/src/szx.c:345-361`). Admission is TinyLFU plus density (`engine/src/szx.c:423-436`).
- The novelty map states it outright: "**In szx, rank no longer decides tier** ... A reviewer will ask why szx is not simply Bf-Tree with hash-determined node boundaries, and the project currently has no answer." (novelty-map:21). It continues: "szx made the numbers competitive by moving toward Bf-Tree, and that move abandoned the novel mechanism." (novelty-map:66).
- The open question as posed: "whether rank = tier can be reinstated *on top of* szx's key-only inner levels: hot keys promoted into a pinned top that routes and stores, while cold inner levels hold keys only. That hybrid is untested. If it cannot tie Bf-Tree on uniform and clustered workloads while winning on scattered skew, the storage-engine paper does not exist." (novelty-map:42).
- szx invariants a hybrid must respect:
  - "Every record lives in exactly one leaf: the run of keys from one separator (inclusive) to the next" (`engine/include/szx.h:11-12`).
  - The validator requires a leaf with a lower bound to start at that separator: `if (hl && (n == 0 || K(x)[0] != lo)) v->ok = false;` (`engine/src/szx.c:962`).
  - Separator insertion unzips down to the leaf and splits it: `sep_insert` → `split` on a leaf creates a new leaf and moves the hot-copy bucket and leaf heat (`engine/src/szx.c:521-535, 597-628`).
  - Separator removal zips leaves back together (`engine/src/szx.c:556-594, 631-653`).
- szz's measured structural price, which a hybrid would inherit for hot keys: "A szz migration can write `O(log_B |G|)` nodes ... In sparse key regions szz pays more" (`docs/szz_theory.md:55`). The real-engine measurements: szz writes 0.0427/op on read-only YCSB-C at 5% (`fix2.csv`), while szx writes 0.0000 (`szx1.csv`). szx says "Promotion never writes; demotion writes only if the copy is dirty" (`engine/include/szx.h:19`).
- Clustered loss mechanism: "When hotness clusters in key space (moving hotspot, YCSB-D 'latest'), a page cache gets it for free. The B+-tree was 8× better on the hotspot at 5%." (q1:332). `fix2.csv`: B+-tree 0.1045 vs szz 0.8676 reads/op. Note that szz's 28k hot keys and 85k migrations (`fix2.csv` row 9) each split cold nodes.

### Inferences
- **What a hybrid looks like, assembled only from existing code paths:**
  1. *Rank:* `level = hot ? HOT_BASE + lvl(g) : level_of(g)`. This reuses szz's `level_for` on szx's `level_of`. Every hot key becomes a separator, even if its hash level is 0.
  2. *Hot inner nodes* (level ≥ HOT_BASE) store key + value + Morris counter, using szz's node layout (`szz.c:52-58`). They are pinned (`ns_set_resident`, as in `szz.c:111, 121`). *Cold inner nodes* stay key-only (`szx.c:68-70`). *Leaves* stay cold-only.
  3. *Promotion* = `sep_insert(key, HOT_BASE+…)`. This unzips cold key-only inner nodes along the path (small writes) and splits the leaf at the key (`szx.c:521-535`). The record then moves out of the leaf into the hot node, so the leaf invariant at `szx.c:962` would have to change to "leaf starts after a hot separator". *Demotion* = `sep_erase` plus a reinsert into the merged leaf. This is szz's `move_tier` pattern (`szz.c:346-358`).
  4. *Lookup:* descend through pinned hot nodes. A hit returns with no I/O. Otherwise continue through cached cold key-only nodes to the leaf. The gap-depth corollary (theory:43) is preserved, because hot keys still cut the cold key space.
  5. *Admission:* keep szx's TinyLFU and density test (`szx.c:423-436`) as the gate on the hot bit. Without it, a clustered hotspot would shred the leaves in the hot range into fragments of one or two records, which is exactly szz's failure.
  6. *Recovery:* checkpoint the hot bit inside the pinned nodes, as szz does. The hot set then becomes a hint again (unlike szx, where it is lost).
- **Expected costs and risks** (these are inferences, not measured):
  - Every promotion now writes at least two leaf extents (split) plus O(levels) small inner nodes. szx writes nothing.
  - Read-only workloads would regain szz-like nonzero write traffic (szz: 0.043/op at 5% YCSB-C).
  - Hot keys clustered in one leaf would split it into many small leaves. This raises the mapping-table overhead (34 B/node) and wastes extent space (≥ 4 KB per extent, `nstore.c:230-232`).
  - The routing DRAM advantage of key-only cold levels (the reason szx fixed uniform) would be kept.
- **What remains of the chain in szx:** hash ranks → canonical, unlogged shape. Rank no longer decides tier. szx's DRAM tier is an external structure keyed by leaf id, which is functionally Bf-Tree's mini-page (prior-art:7).

### Gaps
- No hybrid code exists, and no measurement exists. Whether it ties Bf-Tree on uniform/clustered workloads is unknown. Bf-Tree has not been run as a baseline (novelty-map:60).
- szx vs szz comparisons at 5% come from different runs: `szx1.csv` with 200k ops and `fix2.csv` with 300k ops. There is no single matrix with szz, szx, the B+-tree and 2-Tree on the same workloads. `szx_matrix.csv` (2%) has no szz rows and no uniform/hotspot rows.
- Some B+-tree throughput numbers in `szx_matrix.csv` look anomalous against `real_matrix.csv`: YCSB-C at 2% is 1946 ops/s vs 5807, with reads/op of 1.026 vs 1.111. Throughput comparisons from `szx_matrix.csv` should therefore be treated as noisy. The reads/op values are consistent.

---

## Q5. Concurrency: readers never restructure; migrations queued to one writer; zip/unzip touch one path

### Takeaway
This is design only. The current single-threaded code does the opposite of "readers never restructure": `szz_get` and `szx_get` perform migrations inline. The "one path" claim is approximately right. Unzip follows one root-to-node path. Zip follows the two facing spines below the erased key. The evidence for lock-free reads comes from the in-memory binary prototype, not from the disk engine.

### Cited Findings
- The design statement: "Concurrency | Not built. Design: readers never restructure (migrations queue to one writer); thread-safe node store with per-thread pin lists and latch-free hits." (q1:344).
- Inline restructuring in reads:
  - `szz_get` → `access_key` → `try_admit` → `move_tier` (`engine/src/szz.c:493-511, 476-489, 373-394, 346-358`).
  - `tick` → `rebalance_hot` → `demote_weakest` (`engine/src/szz.c:449-460, 415-429`).
  - Hot-key reads write a counter and dirty the pinned node (`engine/src/szz.c:482`).
  - szx: `szx_get` → `access_cold` → `try_admit` → `demote`/`promote`, and `demote` may write back into a leaf (`engine/src/szx.c:669-693, 395-410, 364-381`).
- The node store is not thread-safe: a single global pin-count array `pinc` and `ns_unfix_all` "release every pin of this op" (`engine/include/nstore.h:61`; `engine/src/nstore.c:358-367`).
- Path locality:
  - `split` recurses into exactly one child per level (`engine/src/szz.c:218-241`).
  - `merge` recurses into `CHILD(xa)[n]` and/or `CHILD(xb)[0]`, i.e. the right spine of the left subtree and the left spine of the right subtree (`engine/src/szz.c:243-269`).
  - Theorem 5 claims "Only nodes on `x`'s search path change" (`docs/szz_theory.md:51`). The zip step in its own proof is "a zip of `x`'s two child subtrees along their facing spines" (`docs/szz_theory.md:53`). Those spines lie below x, on the search paths of x's neighbours.
- Hazard noted by the project's research: "a reader that descends during an in-place unzip can be stranded in the wrong spine and return a false 'absent'" (fixes-report:49). The recommended safer design is "One writer path-copies each insert, delete or rerank and publishes it with a single atomic root store" (fixes-report:49).
- Measured evidence (in-memory binary only): biased zip-zip lock-free reads at 8 threads reached 10.97 Mlookups/s vs splay 0.89 (q1:163-164). "Single-threaded, splay is faster on zipf, so this advantage exists only with concurrency." (q1:173).
- The zip-zip authors state the problem is open: "there remains no known non-blocking implementation" (novelty-map:27, quoting arXiv 2307.07660).

### Inferences
- "Readers never restructure" would need three changes. Reads would only append candidate keys to a queue, and admission (`try_admit`) would move to the writer. Hot-key counters would also need moving out of the pinned node, or would need atomic updates. Today `szz.c:482` writes the node from the read path.
- rank = tier makes concurrency *harder* than in szx. In szz a promotion restructures cold nodes, a zip plus an unzip across up to two subtrees. In szx a promotion is only a DRAM hash-map insert (`szx.c:345-361`), so its tier change needs no structural latching. This counts against the forced chain when concurrency is included.

### Gaps
- No concurrent disk-engine code or measurements exist, so the multi-threaded behaviour of szz or szx cannot be assessed.
- Path-copying under shadow paging was not analysed in the docs. The mapping table (`nstore.h:6-7`) might make copy-on-write cheaper, but that is untested.
