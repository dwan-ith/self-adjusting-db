# Factor analysis: does "rank decides tier" pay? (2026-12-13)

2^20 records x 120 B (~134 MB), one thread, Windows, unbuffered I/O, 300k warm-up + 300k measured ops,
one run per point. Reads/op and writes/op are node I/Os per operation (throughput omitted: runs shared the disk).

Engines (same node store, redo log and shadow checkpoints):

| name | what it adds |
|---|---|
| btree | disk B+-tree, 4 KB nodes, GCLOCK (inner weight 3) |
| btreep | btree with every inner node pinned |
| twotree | 2-Tree (DRAM hot record tree over btree, records move) |
| szx | canonical hash-ranked key-only inner levels + per-leaf record tier (alpha=0.5, kappa=8) |
| szxp | szx with every inner node pinned |
| szxr | szxp + one heat-per-byte rank over records and leaves: records admitted only above the median cached leaf, no fixed share, leaf clock weight from heat |

Sources: btree/twotree from `szx_matrix.csv`, szx from `szx_matrix_k8.csv`, the rest from `factor_matrix.csv`.

## Reads/op (writes/op)

| budget | workload | btree | btreep | twotree | szx | szxp | szxr |
|---|---|---|---|---|---|---|---|
| 2% | ycsb-a | 1.056 (.398) | 1.000 (.500) | 0.821 (.281) | 0.748 (.234) | 0.464 (.235) | **0.458** (.232) |
| 2% | ycsb-b | 1.029 | 1.000 | 0.865 | 0.744 | 0.461 | **0.454** |
| 2% | ycsb-c | 1.026 | 1.000 | 0.868 | 0.740 | 0.457 | **0.450** |
| 2% | ycsb-d | 0.592 | 1.000 | 0.672 | 0.530 | 0.477 | **0.427** |
| 2% | ycsb-e | 3.073 | 3.116 | 3.437 | 2.302 | **2.071** | 2.098 |
| 2% | ycsb-f | 1.026 | 1.500 | 0.868 | 0.785 | **0.468** | 0.690 |
| 2% | hotspot | **0.751** | 1.000 | 0.869 | 0.761 | 0.866 | 0.917 |
| 2% | uniform | 1.325 | 1.000 | 1.794 | 1.234 | **0.994** | 0.995 |
| 5% | ycsb-a | 0.586 | 0.586 | 0.428 | 0.393 | 0.375 | **0.363** |
| 5% | ycsb-c | 0.586 | 0.586 | 0.417 | 0.375 | 0.358 | **0.344** |
| 5% | ycsb-d | 0.363 | 0.361 | 0.395 | 0.348 | 0.336 | **0.287** |
| 5% | ycsb-e | 2.203 | 2.189 | 2.542 | 1.781 | **1.738** | 1.744 |
| 5% | ycsb-f | 0.586 | 0.586 | 0.417 | 0.396 | **0.375** | 0.379 |
| 5% | hotspot | **0.104** | **0.104** | 0.392 | 0.122 | 0.116 | 0.114 |
| 5% | uniform | 0.979 | 0.979 | 1.085 | 1.000 | **0.970** | 0.974 |
| 20% | ycsb-c | 0.393 | 0.393 | 0.341 | **0.284** | 0.285 | 0.287 |
| 20% | ycsb-d | 0.200 | 0.200 | 0.231 | 0.190 | 0.190 | **0.176** |
| 20% | ycsb-e | 1.601 | 1.601 | 1.877 | 1.302 | **1.300** | 1.325 |
| 20% | hotspot | 0.093 | 0.093 | 0.097 | **0.089** | **0.089** | **0.089** |
| 20% | uniform | 0.873 | 0.873 | 0.901 | **0.847** | **0.847** | 0.856 |

(ycsb-b and ycsb-f at 5%/20% and ycsb-a at 20% follow ycsb-c; full rows in the CSVs.)

## Findings

1. **Pinning inner nodes is not free for a B+-tree at 2%.** btreep reads exactly one leaf per point op:
   its inner nodes plus the mapping table use nearly the whole 2.7 MB, so no leaf survives. It wins
   uniform (1.325 -> 1.000) and loses hotspot, ycsb-d and ycsb-f. The fair B+-tree baseline is the
   better of btree/btreep per point; at 5% and 20% they are identical.
2. **The big step is szx's structure plus pinned key-only inner levels.** On skewed YCSB at 2%,
   szxp reads 0.46 vs 1.00 for the best B+-tree (-54%) and 0.87 for 2-Tree (-47%). At 5%: -38% vs
   B+-tree, -14% vs 2-Tree. At 20%: -28% and -17%. Writes are 40-50% lower on update-heavy workloads.
   Scans read 25-33% fewer nodes, but ~35% more bytes (larger variable leaves).
3. **The single rank threshold (szxr) is not a consistent gain.** Against szxp: -1-2% at 2% and
   -3-4% at 5% on ycsb-a/b/c, -10-15% on ycsb-d (latest-key reads), but +47% on ycsb-f at 2% and
   +6% on hotspot at 2%, and about +1% at 20%. Far below the 15-20% bar set for rank = tier as the
   headline contribution.
4. **Losses that remain:** the moving hotspot at 5% (0.114 vs 0.104 for the B+-tree) and scan bytes.
   Uniform is a tie (within 3%).

## Implication for the paper

The gains come from (a) a per-leaf record tier (Bf-Tree's idea) and (b) compact canonical key-only
inner levels that fit in DRAM. "Rank decides tier" as a unified admission rule adds little.
The defensible thesis is the canonical, history-independent engine (identical replicas, structural
diff) that also matches or beats a B+-tree, not rank = tier. Missing for any top venue: a Bf-Tree
baseline, multi-thread, Linux NVMe, 10-50 GB data, repeated runs.
