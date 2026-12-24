/*
 * szx.h — Stratified zip tree with a frontier record tier (key-only inner
 * levels). The second-generation szz design.
 *
 * Structure (canonical, history independent):
 *  - Each key k has a geometric rank g(k) from a seeded hash, so its level
 *    l(k) = 0 if g < leaf_band, else 1 + (g - leaf_band) / band.
 *  - Keys with l >= 1 are separators. Inner nodes hold KEYS ONLY: an inner
 *    node of level L holds the level-L keys lying between two consecutive
 *    higher-level keys (a blocked zip/skip structure, as in szz).
 *  - Every record lives in exactly one leaf: the run of keys from one
 *    separator (inclusive) to the next. Leaves are exactly full (no fill
 *    factor) and their expected size is 2^leaf_band records.
 *  - The whole shape is a function of (key set, seed), so it is never
 *    logged: recovery = last shadow checkpoint + logical redo.
 *
 * Frontier record tier (the DRAM tier for individual records):
 *  - A hot record is a CLEAN COPY kept in DRAM at the frontier of its leaf
 *    (addressed by the leaf's id, found by the same root-to-leaf descent).
 *    Promotion never writes; demotion writes only if the copy is dirty.
 *    Updates to hot records are absorbed in DRAM (write-back + redo log).
 *  - Admission: TinyLFU (doorkeeper + decayed count-min of Morris counters)
 *    against sampled victims with hysteresis, PLUS a density test: a record
 *    is admitted only if it is at least kappa times hotter than the average
 *    record of its leaf. Heat spread evenly over a leaf is cheaper to keep
 *    as a page (the leaf cache does it); concentrated heat is cheaper to
 *    keep as a record. The record tier only takes what pages cannot.
 *  - DRAM accounting: the record tier's ACTUAL bytes are subtracted from the
 *    leaf cache budget, so unused record capacity goes to the page cache.
 */
#ifndef SZX_H
#define SZX_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "nstore.h"
#include "wal.h"

typedef struct {
    uint32_t vsize;          /* payload bytes per record (fixed)              */
    unsigned band;           /* rank bits per inner level (default 6)         */
    unsigned leaf_band;      /* rank bits of the leaf level (default 5)       */
    size_t   budget;         /* DRAM bytes: everything (cache, tiers, indexes)*/
    double   half_life;      /* decay window in accesses (0 = 10 x capacity)  */
    double   kappa;          /* density test factor (0 = off; bench uses 8)  */
    uint64_t seed;
    int      sync_every;     /* commit the log every k updates                */
    bool     use_wal;
    bool     pin_inner;      /* keep every inner node resident (rank >= 1)   */
    bool     rank_tier;      /* one heat-per-byte rank over records, leaves
                              * and inner nodes decides DRAM residency: inner
                              * nodes pinned (heap order: ancestors of all),
                              * records admitted only above the rank of the
                              * marginal cached leaf, no fixed hot share.
                              * Implies pin_inner.                           */
} szx_config;

typedef struct {
    uint64_t gets, puts, dels, scans;
    uint64_t hot_hits, promotions, demotions, writebacks;
    uint64_t admission_tests, density_rejects;
    uint64_t nodes_visited;
    uint64_t tier_rejects, tier_demotions;   /* rank_tier: below the threshold */
    int      tau_q;                          /* rank_tier: current threshold   */
    uint64_t miss_by_level[16];
} szx_stats;

typedef struct szx szx;
typedef bool (*szx_scan_fn)(void *ctx, uint64_t key, const void *val);

szx  *szx_open(const char *path, const szx_config *cfg, bool create);
void  szx_close(szx *db);                 /* checkpoint, then close          */
void  szx_crash(szx *db);                 /* close with no checkpoint        */
bool  szx_get(szx *db, uint64_t key, void *out);
void  szx_put(szx *db, uint64_t key, const void *val);
bool  szx_del(szx *db, uint64_t key);
size_t szx_scan(szx *db, uint64_t lo, uint64_t hi, szx_scan_fn fn, void *ctx);
void  szx_checkpoint(szx *db);
void  szx_commit(szx *db);
/* Cap the record tier at `share` of the DRAM left after fixed overheads.
 * It is a cap, not a reservation: bytes it does not use go to the cache. */
void  szx_set_hot_share(szx *db, double share);
void  szx_set_hot_capacity(szx *db, size_t records);   /* tests            */
size_t szx_hot_capacity(const szx *db);
size_t szx_hot_count(const szx *db);
size_t szx_size(const szx *db);
size_t szx_dram_bytes(const szx *db);
const szx_stats *szx_get_stats(const szx *db);
nstore *szx_store(szx *db);
void  szx_reset_stats(szx *db);
uint64_t szx_shape_hash(szx *db);         /* logical tree digest (test)     */
bool  szx_validate(szx *db);              /* full structural check (test)    */
void  szx_last_leaf(const szx *db, nid_t *id, int *n);
bool  szx_iter_leaf_buf(const szx *db, const void *buf, szx_scan_fn fn, void *ctx);

#endif
