/*
 * minisim.h - online selection of the record/page memory split by miniature
 * simulation (Waldspurger et al., USENIX ATC 2017), applied to a two-granularity
 * cache.
 *
 * A fixed fraction 2^-shift of LEAVES (chosen by hash, so the spatial locality
 * inside a leaf is preserved) is fed to a few metadata-only caches. Each one
 * plays a different static policy (record share, density gate) at a budget
 * scaled by the same fraction. The engine runs whichever policy has the lowest
 * simulated I/O cost. "Pages only" and "records only" are always candidates, so
 * the controller has no regime in which the simple rules are out of its reach.
 */
#ifndef MINISIM_H
#define MINISIM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MS_NPOL    4u
#define MS_MAX_POL 6u

typedef struct {
    double share;   /* record tier cap as a fraction of cacheable memory */
    bool   gate;    /* admit only records hotter than kappa x their leaf's mean */
    bool   dig_pin; /* WP3: true = pin all canonical digest sidecar pages in DRAM */
} ms_policy;

typedef struct minisim minisim;

/* cacheable = bytes shared by unpinned pages and records at the real budget. */
minisim  *minisim_create(size_t cacheable, size_t bytes_per_rec, size_t max_sim_bytes,
                         double read_us, double write_us, uint64_t seed);
/* WP3: 3-way controller (pages, records, digests). d_pin_bytes = total live digest bytes. */
minisim  *minisim_create_3way(size_t cacheable, size_t d_pin_bytes, size_t bytes_per_rec,
                              size_t max_sim_bytes, double read_us, double write_us, uint64_t seed);
/* Restart with a new budget but keep the chosen policy (inner nodes were pinned, the
 * page table grew, ...). */
minisim  *minisim_resize(minisim *m, size_t cacheable, size_t bytes_per_rec, size_t max_sim_bytes);
minisim  *minisim_resize_3way(minisim *m, size_t cacheable, size_t d_pin_bytes,
                              size_t bytes_per_rec, size_t max_sim_bytes);
void      minisim_update_d_pin(minisim *m, size_t d_pin_bytes);
size_t    minisim_cacheable(const minisim *m);
size_t    minisim_d_pin_bytes(const minisim *m);
unsigned  minisim_npol(const minisim *m);
bool      minisim_is_3way(const minisim *m);
void      minisim_destroy(minisim *m);
bool      minisim_sampled(const minisim *m, uint32_t leaf);

/* One access to a sampled leaf. freq/vfreq use the engine's own counters: freq is
 * the key's current count, epoch the current decay epoch (counts halve once per epoch).
 * dense_ok is the density-gate verdict; page_only marks scans. */
void      minisim_access(minisim *m, uint32_t leaf, uint32_t leaf_bytes, uint64_t key,
                         uint8_t freq, uint16_t epoch, bool dense_ok, bool is_write,
                         bool page_only);
/* WP3: record digest sidecar I/Os (reads + writes) observed during a root-digest sweep.
 * Charged to unpinned-digest candidates scaled by 2^-shift; pinned candidates pay 0. */
void      minisim_digest_sweep(minisim *m, double d_reads, double d_writes);
/* Close a decision window; returns true if the chosen policy changed. */
bool      minisim_decide(minisim *m);
ms_policy minisim_current(const minisim *m);
size_t    minisim_dram_bytes(const minisim *m);
unsigned  minisim_shift(const minisim *m);
uint64_t  minisim_switches(const minisim *m);
double    minisim_cost(const minisim *m, unsigned p, ms_policy *out);

#endif /* MINISIM_H */
