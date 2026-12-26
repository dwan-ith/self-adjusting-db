# Next Steps — Post-Phase 3 Action Plan

*Last updated: 2026-12-26 (after completing Phases 0–3: WP0, Gate A, Gate B, Gate C, and Gate D).*

---

## 1. Strategic Decision (Keep Papers 1, 2, and 3 Separate)

The Phase 3 results (`reports/Phase3_gates_C_D_results.md`) give a clear answer on how to organize the manuscripts:

| Paper | Scope & Framing | Status | Target Venues (verify quartile) |
|---|---|---|---|
| **Paper 1** (Priority 1 — Systems) | **2-way adaptive page/record memory splitting (`adse_sim`)** across multiple persistent backends (`btree`, `prolly`, `canon`). Beats `adse_ackey`, `adse_ghost`, and static rules. | Strong Q1 candidate; needs 2 small fixes + 10 GB real-NVMe & external-system runs | VLDBJ, ACM TOS, IEEE TKDE |
| **Paper 3** (Priority 2 — Comparison / Design Space) | **History-independent storage under tight memory (`canon` vs. `prolly` vs. `btree`)**: includes (a) how a 3-way digest pool rescues sidecar-based `canon` by 36–60% when fixed 4 KB pages are required, (b) why embedded-digest `prolly` + record caching still dominates on I/O count (with a bytes-transferred vs. IOPS tradeoff analysis), and (c) differential sync bandwidth (`bench_sync`). | Best framed as a systematic study rather than a "strictly better engine" | VLDBJ, IEEE TKDE, Information Systems, ACM TOS |
| **Paper 2** (Independent — Algorithms) | **Online frequency-biased Zip-Zip Trees (`zz_fast`, `bzz`)**: restructures 155–317× less often than splay trees for better multi-threaded scaling (openly reporting that splay wins at 1T and B-tree/ART win at 12T). | Independent track; needs real-code comparisons, concurrent insert/delete, and decayed-counter proof | ACM TALG, Algorithmica, ACM JEA |

> **Why not merge Papers 1 + 3 around `canon`'s 3-way digest pool?**
> Even with the 3-way digest pool cutting `canon`'s I/O substantially (Gate A & Gate C), Dolt-style `prolly` + `minisim` (`adse_sim3prolly`) **beat `canon` on every single synthetic and real-trace workload at both 5% and 10% RAM** (by 2–48% synthetic, 3–24% real traces) because `prolly` embeds 20-byte child hashes inside pinned inner nodes (0 sidecar disk I/O) and packs variable-size chunks tightly.

---

## 2. Immediate Fixes for Paper 1 (Before 10 GB Runs)

These two targeted fixes address the only weaknesses found in the frozen held-out test (`engine/results/p1_heldout.csv`, 378/378 rows):

1. **Fix record-cache under-fill (closes the `zzt` gap at 10–20% RAM)**
   - **What we found:** `adse` currently requires **3 accesses** to admit a record (doorkeeper + `c >= 2` in `engine/src/cost_ctrl.c`), leaving half of the record cache empty at 10–20% RAM (e.g., `twitter_017 @ 20%`: only 17.1% of RAM used, 0 evictions). `zzt` admits after **2 accesses** (`freq >= 2`, no doorkeeper) and fills its cache.
   - **Change:** When `HotIndex` still has free space below its target cap (`cur_hb < max_hb`), bypass the doorkeeper and admit on the 2nd access. Re-engage the doorkeeper once the record tier is full to preserve scan resistance.
   - **Verification:** Re-run on fresh unseen seeds (e.g., seeds `4, 5, 6`) and verify both `reads/op` vs. `zzt` and scan-heavy workloads (`phase:0.99:0.00:0.50:0.00`).

2. **Slightly tighten `minisim` switching margin (fixes `ycsb-d @ 20%` stuck-at-50%)**
   - **What we found:** On `ycsb-d @ 20%`, `minisim` ranked `0.95` (`6.44`) ahead of `0.50` (`6.70`), but the `3.9%` gap fell just under the hysteresis threshold, causing the only real regret spike (`+33.7%`).
   - **Change:** Evaluate lowering `MS_MARGIN` (e.g., `0.03` → `0.02` in `engine/src/minisim.c`) on **fresh held-out seeds** (do not tune on the old `p1_heldout` seed `3`).

3. **Keep hard DRAM budget guard enabled**
   - Confirm `peak_dram_bytes / budget_bytes <= 1.01` across all workloads (already verified at `100.00–100.01%` on `ycsb-d` in `engine/results/wp0_budget_check.csv`; also tighten the 64-op compaction batch slack that produced 4 cells between `101.05–102.00%` in `p1_heldout.csv`).

4. **Update theory notes to match `minisim`**
   - Rewrite `docs/adse_theory.md` so its proofs/analysis describe the miniature-simulation controller (`minisim.c`) rather than the superseded Lagrangian cost model.

---

## 3. Phase 4 — 10 GB Linux NVMe Evaluation & Real Systems (Paper 1 + Paper 3 Shared Setup)

### 3.1 Pre-flight Metadata Shrinking (for 1%–2% RAM at 10 GB)
- At **10 GB** (`N = 2^26` ≈ 67.1M records, ~2.1M leaves), fixed metadata in `engine/src/nstore.c` (`ns_entry` + `pinc`) and `engine/src/freq_est.c` (`leaf_meta`) consumes **~122 MB**, which exceeds a **1% RAM budget (100 MB)**.
- **Action:** Pack `ns_entry` and allocate `fe_leaf` sparsely/lazily (hash table of active leaves only) before running the `1%` DRAM column.

### 3.2 Real-Device Benchmark Protocol
- **Storage path:** Always place DB and WAL files on native Linux `ext4` under `/var/tmp` (**69 GB free** on `/dev/nvme0n1p5`), **never** on `ntfs3` (earlier `SIGKILL` tests showed `ntfs3` driver corruption/EOF zero-tail artifacts). Keep a safety check stopping runs if free space drops below `10 GB`.
- **I/O mode:** Run **real `O_DIRECT`** (unset `NS_COUNT_ONLY`) so latency (`p50`, `p99`, `p99.9`), throughput (`ops/s`), and NVMe bandwidth reflect physical I/O.
- **Methodology:** Precondition NVMe working files before timing, randomize engine execution order per `(workload, budget, seed)`, and run **5 independent seeds**.
- **Required metrics:** `ops/s`, `p50/p99/p99.9`, `data_reads_op`, `data_writes_op`, **`data_read_bytes_op`, `data_write_bytes_op`** (critical for fair `prolly` 16 KB chunk vs. `canon`/`btree` 4 KB page comparison), `wal_bytes_op`, `peak_dram_bytes`.

### 3.3 Systems to Compare (Already Installed / Cloned)
- **Internal engines:** `adse_sim` (`btree` and `prolly` backends), `adse_sim3canon` (for Paper 3), `adse_page`, `adse_rec`, `adse_5050`, `adse_kappa`, `adse_ackey`, `adse_ghost`, `zzt`.
- **Microsoft Bf-Tree (ready):** Built at `~/.cache/sadb_bftree_target/release/bftree_harness` (fixes for `it.next(&mut out_buf)` and `/var/tmp` already applied to `engine/bench/bftree_harness/src/main.rs`).
- **RocksDB v9.10.0 (needs 1 build flag):** Cloned at `~/.cache/sadb_third_party/rocksdb`. Rebuild `librocksdb.a` adding `EXTRA_CXXFLAGS="-include cstdint"` (for GCC 15 compatibility), then compile `engine/bench/bench_real` with `ROCKSDB=$HOME/.cache/sadb_third_party/rocksdb`.
- **Dolt 2.9.1 (ready):** Installed at `~/.local/bin/dolt` for commit/sync comparison (Paper 3).

### 3.4 Experiment Matrix
- **Scale & budgets:** `N = 2^26` (`vsize = 120`, ~8.6–10.5 GB DB), DRAM budgets `1%` (after metadata shrinking), `2%, 5%, 10%, 20%`.
- **Real traces (`engine/data/traces/`):** Replay **both** locality-preserving v2 (`.tr2`, `trace-native:`) **and** scrambled v1 (`.bin`, `trace-scrambled:`) for `twitter_017`, `twitter_018`, `twitter_024`, `twitter_045`, `twitter_052`, and `meta_kv1`.
- **Range scans & shifts:** Scan selectivity sweep, `ycsb-e`, sudden phase-change workloads (`multiphase`).
- **Multi-threaded scaling:** Sharded `adse_mt` (`engine/bench/bench_adse_mt.c`) pinned to P-cores (`cpu0–11`) at `1, 2, 4, 8, 12` threads.
- **Component ablations (Paper 1):** Vary `minisim` sample rate (`shift`), candidate grid size, switching margin (`MS_MARGIN`), and value sizes (`32 B, 100 B, 256 B, 1 KB`).

---

## 4. Paper 3 — Remaining Specific Tasks

1. **Report bytes/op alongside I/O counts for `prolly` vs. `canon` vs. `btree`**
   - Variable-size `prolly` chunks can reach `16 KB` vs. `4 KB` fixed pages in `canon`/`btree`. Measure both request count and bytes transferred (and real NVMe latency) to map exact crossover points.
2. **Differential sync benchmark (`bench_sync`)**
   - Compare `canon` vs. `prolly` (and real **Dolt 2.9.1** for commit/diff/sync) across divergence rates (`0.01%`, `0.1%`, `1%`, `5%`) under equal digest-freshness policies.
3. **Read & cite closest prior work in full**
   - Complete full-text review of **MHOT** (PODS 2024 split rule), **Merkle Search Trees**, **Dolt** (`go/store/prolly/tree/node_splitter.go` — already audited and confirmed to match `cbt.c`'s Weibull CDF `K=4, L=4096, min=512, max=16384`), and **TurboIndex** (for Paper 1 overlap check).
4. **Update framing & claims**
   - Clearly state single-threaded scope (or benchmark sharded MT if added).
   - Either prove the variable-size update window bound or state it explicitly as empirically measured.
   - Address `hotspot @ 5%` `D=off` residual overhead (`+24.16%` in `wp1_c3_fixed.csv`)—verify whether `t->st` 1-byte/node array or sidecar metadata flags pushed `hotspot` across its tight working-set cliff.

---

## 5. Paper 2 — Independent Algorithms Track

1. **Compare against the authors' actual C++ code**
   - `Aksenov239/splaylist` (authors' **Splay-List** and **CBTree**) is already cloned at `~/.cache/sadb_third_party/splaylist`.
   - Build and benchmark `zz_fast` / `bzz` directly against it on identical workloads.
2. **Add concurrent structural `insert` and `delete` to `zz_fast.c`**
   - Replace `realloc`-based arena growth with a **chunked slab pool** and add **epoch-based memory reclamation (EBR)**.
   - Verify with ThreadSanitizer (`-fsanitize=thread`) across up to 12 threads, ensuring isolated tree state per thread-count run.
3. **Complete & audit all proofs in `docs/paper2_theory.md`**
   - Extend **Theorem 3** (Morris counter error bound) to cover **epoch-decayed** counters.
   - Have all remaining theorems independently checked (note: Theorem 4(2) and Corollary 2.2 were already corrected in commit `129bac9`).
4. **Blocked tree (`bzz.c`) & hardware measurement polish**
   - Replace `bzz.c`'s periodic full sweep with incremental sweeping and test higher-resolution counters to close the gap to the blocked offline oracle.
   - Lock CPU governor to `performance` and enable PMU cache-miss counters (`perf_event_paranoid`) if running with `sudo`, pinning threads to P-cores (`cpu0–11`).
5. **Reframe paper honestly**
   - Rewrite abstract/introduction around **155–317× sparser restructuring than splay** enabling multi-threaded scaling, openly reporting that splay wins at 1T and B-tree/ART win at 12T.
   - Report the adaptive half-life selector as a negative/separate result if it does not improve in-memory cumulative latency.

---

## 6. Reproducibility, Cleanup & Git Hygiene

- Keep `PAPER_1_3_Q1_PLAN.md` and `PAPER_HANDOFF.md` untracked (do not push unless explicitly requested).
- Add one script per paper that rebuilds every table and figure directly from committed CSVs in `engine/results/` with fixed seeds and configs.
- Run the full C11 test suite (`15` release tests + ASan/UBSan/TSan) on an idle machine before finalizing commits.
- Remove temporary DBs in `/var/tmp/sadb_*` after each benchmark batch.

---

## Key Reference Files & Reports

- Phase 3 report (Gates C & D, WP1 C3): [Phase3_gates_C_D_results.md](file:///run/media/apps/Documents/College/RVCE/EL/self-adjusting-db/reports/Phase3_gates_C_D_results.md)
- WP0 budget check CSV: [wp0_budget_check.csv](file:///run/media/apps/Documents/College/RVCE/EL/self-adjusting-db/engine/results/wp0_budget_check.csv)
- WP1 Gate A CSV (990 runs): [wp1_gateA.csv](file:///run/media/apps/Documents/College/RVCE/EL/self-adjusting-db/engine/results/wp1_gateA.csv)
- WP2 Gate B CSV (378 unique rows): [p1_heldout.csv](file:///run/media/apps/Documents/College/RVCE/EL/self-adjusting-db/engine/results/p1_heldout.csv)
- WP3 Gate C CSV: [wp3_gateC.csv](file:///run/media/apps/Documents/College/RVCE/EL/self-adjusting-db/engine/results/wp3_gateC.csv)
- WP4 Gate D CSV: [wp4_gateD.csv](file:///run/media/apps/Documents/College/RVCE/EL/self-adjusting-db/engine/results/wp4_gateD.csv)
- Gate analysis scripts: [analyze_gates_a_b.py](file:///run/media/apps/Documents/College/RVCE/EL/self-adjusting-db/scripts/eval/analyze_gates_a_b.py), [analyze_phase3.py](file:///run/media/apps/Documents/College/RVCE/EL/self-adjusting-db/scripts/eval/analyze_phase3.py)
- Downloaded real traces (`v1` `.bin` & `v2` `.tr2`): `engine/data/traces/` (`twitter_017/018/024/045/052`, `meta_kv1`)
