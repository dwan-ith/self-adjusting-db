# Canonical B-tree: gate results (2026-12-24)

1M records of 8+120 bytes, 200k warm-up and 200k measured operations, DRAM 5% of
data unless stated, all trees on the same store, log and cache (`bench_cdb`).
I/O counts are exact (`NS_COUNT_ONLY=1`); no timing is claimed. One seed, except
inserts at 5% (three). Data: `engine/results/canonical_gates.csv`,
`canonical_sync.csv`. "Prolly" is our own Dolt-style tree, target chunk 4096 or
3000 bytes; its rule was written from memory of Dolt and not checked against the
source.

## Verdict

- **Gate 1 (within 10% of the B+-tree on reads and bytes, 25% on writes): narrow
  miss.** Lookups and updates without the record cache +0.1 to +0.8% reads,
  scans +2%. Inserts +10.4 to +10.7% reads (three seeds) and +14% writes; +11.8%
  reads with the record cache.
- **Gate 2 (clear win over prolly on reads, writes or memory): not met.** Against
  prolly:3000 on inserts: 9% fewer reads, 12% fewer writes, 14 to 16% fewer
  bytes. On point lookups and updates: reads within about 1%, 4 to 6% fewer
  bytes. Prolly:4096 moves 47 to 50% more bytes on these but issues slightly
  fewer requests, and 21% fewer on scans.
- **Memory:** at 2% DRAM canonical used 2.77 MB and prolly:3000 3.31 MB, but
  prolly:4096 fitted the 2.68 MB budget and needed 0.81 reads per lookup against
  1.00. No win here either.
- **Gate 3 (sync cost follows the change, not database size): met, but not
  distinctive.** Equal replicas with different histories: 32 bytes for both
  canonical and prolly; the B+-tree resends all of its data. With 1M records and
  1,000 changes: canonical 4.8 MB, prolly:4096 5.0 MB. For 1 to 100 changes
  prolly is cheaper (partly because it keeps 20-byte digests, ours 32).

By the rule set in advance, the canonical tree does not carry an engine paper by
itself. It is usable as one design point in the study of where heat should live.

## A finding for that study

One fixed density threshold (kappa) cannot serve both workloads (canonical tree,
5% DRAM, reads per operation; the other trees behave alike):

| Record cache | YCSB-C | Moving hotspot |
|---|---|---|
| none | 0.588 | 0.109 |
| kappa 4 | **0.329** | 0.186 |
| kappa 16 | 0.415 | 0.110 |

Caching records nearly halves I/O when hot keys are scattered and adds 71% when
they are adjacent. A model that predicts the right choice is the open problem.
