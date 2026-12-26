# Paper 1: fixing the record/page split (status 2026-12-26)

**Status: incomplete.** The held-out grid stopped after 34 of 378 runs because the disk fell
below the 10 GB safety limit. Conclusions below say which data they rest on.

## The question

Memory can hold whole 4 KB pages or single records. Which mix needs the fewest disk reads?
The original cost model (`adse_cost`) lost to simple fixed rules. The target was to match or
beat the best fixed rule on every workload, and to beat `zzt`.

## Why the original model lost (1M x 120 B records, 5% memory)

1. Bookkeeping took about a third of the memory budget (28 bytes per disk page).
2. Old popularity faded too slowly, so newly hot records were refused.
3. The price of memory was a noisy estimate, which made pages flip back and forth.
4. Decisions used live disk timings, so repeated runs gave different answers. The old
   `test_adse` failed in 2 of 3 runs for this reason.
5. Memory freed by the record cache was never returned.

## The replacement (`adse_sim`, `src/minisim.c`)

A hash-chosen sample of tree leaves feeds four small metadata-only caches, one per candidate
rule: pages only, 50% records, 95% records, and 95% records with a density gate. The engine
runs the rule with the lowest simulated I/O. All simulator memory counts against the budget
(at most 2% of it). There is no learning and no timing dependence. The bookkeeping fixes and
exact 4-bit counters apply to every policy except `adse_cost`, so the fixed rules improved too.

New baselines, both our own code: `adse_ghost` (ARC-style ghost caches, by bytes) and
`adse_ackey` (the step rule from AC-Key, not that system's code).

## Results: disk reads per operation, lower is better

### Held-out, final build (seed 3, 5% memory): 3 of 42 cells

| workload | page | rec | 50/50 | kappa | old cost | ghost | ackey | **sim** | zzt | sim vs best fixed |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| ycsb-a | .617 | .346 | .373 | .358 | .403 | .360 | .349 | **.347** | .363 | +0.4% |
| ycsb-c | .617 | .312 | .349 | .326 | .409 | .331 | .316 | **.315** | .331 | +1.0% |
| ycsb-d | .399 | .558 | .353 | .449 | .595 | .406 | .344 | **.336** | .360 | -4.6% |

### Development grid, earlier build: 14 cells

Source: `engine/results/p1_development_grid.csv` (8 synthetic, seed 2; 6 real traces; 5%).
We changed the counters after seeing this grid, so it is **not** held-out evidence.

| policy | mean vs best fixed rule | worst cell | cells where sim is >1% better / worse |
|---|---:|---:|---:|
| page only | +48.6% | +247.9% | 12 / 1 |
| records only | +10.9% | +179.0% | 4 / 5 |
| 50/50 | +14.7% | +174.9% | 11 / 1 |
| kappa | +7.1% | +31.1% | 9 / 3 |
| old cost model | +21.9% | +106.4% | 11 / 2 |
| ghost (ARC-style) | +7.7% | +22.2% | 11 / 0 |
| ackey rule | +9.1% | +178.2% | 6 / 0 |
| **sim** | **+0.2%** | **+3.4%** | - |
| zzt | +10.4% | +216.4% | 9 / 2 |

"Best fixed rule" is picked per cell afterwards, among page, rec, 50/50 and kappa.

## Verdict against the target

- **Match or beat the best fixed rule everywhere: nearly, not strictly.** It loses by up to
  3.4% in some cells and wins on ycsb-d and multiphase. No fixed rule is close to safe:
  each is at least 31% worse than the best in some cell.
- **Beat `zzt` everywhere: no.** It wins on most cells, but `zzt` needed about 9% fewer reads
  on two Twitter traces (018: .290 vs .318; 052: .413 vs .452). Exact counters narrowed this
  to about 7% and 3% (.311 and .427), measured on the same traces used to choose that change.
  The remaining gap is unexplained.
- **`adse_ackey` is the baseline to worry about.** It is within about 3% of sim except where
  pages win (hotspot: .300 vs .111).

The claim the data can support is robustness (never far from the best rule), not best-ever
performance. That is worth a paper only if it survives the full grid, larger data and
real systems.

## Novelty

Neither simulated caches nor adaptive splits are new. Closest work: Waldspurger et al.
(ATC 2017, miniature simulation), AC-Key (ATC 2020, ghost-cache split in an LSM), AdCache
(EDBT 2026, learned split in RocksDB), AMG-Buffer (2021, page plus tuple buffer), Cliffhanger
(NSDI 2016), and TurboIndex (full text not read). The candidate claim is narrow: choosing
whole record/page configurations for a B+-tree by leaf-sampled simulation, with all metadata
charged to the budget. We found no prior system doing this, but the search was not exhaustive.

## Limits

- Only 1M records (about 128 MB). The target is 10 GB or more on Linux.
- Disk read counts are exact; speeds and latencies are not usable (OS cache, shared laptop).
- The traces have hashed keys, so any real closeness between keys is lost.
- `adse_rec` and `zzt` went 3-4% over the memory budget on ycsb-d.
- 2% budgets are infeasible at this scale: fixed metadata alone exceeds them.
- The 5% trace cells were already seen on the earlier build, so they are not fully held out.
- Scans are only approximated in the simulator. Bf-Tree has not been run.

## Tests on the final build

`test_adse` passed, including the simulator and crash-kill checks. The full-suite rerun was
interrupted: zipzip, zz_fast_art, nstore and dbt passed; szz hit its 280 s limit on a heavily
loaded machine and has no result; the other ten did not finish. `src/szz.c` and the storage
layer under it are unchanged by this work.

## To finish

1. Free disk space, then rerun `engine/bench/p1_heldout.sh` (it skips finished runs) and
   `python scripts/eval/p1_heldout.py`.
2. Rerun the test suite on an idle machine.
3. Repeat at 10 GB or more on Linux with 5 seeds, traces with real key order, and Bf-Tree.
