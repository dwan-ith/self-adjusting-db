/*
 * szz.h — Stratified Zip-Zip store: the blocked zip-zip tree as a disk
 * storage engine.
 *
 * One tree holds every record. Rank = (hot bit, geo + bias); geo comes from
 * a hash of the key, so a node's shape is a pure function of its records
 * and their (hot, bias) metadata — nothing about structure is logged.
 * Nodes whose level is in the hot class are pinned in DRAM (the hot tier);
 * every other node is a variable-size page in the node store, cached under
 * the same DRAM budget. Migration between tiers is a re-rank: one zip on
 * the way out and one unzip on the way in.
 *
 * Hot-class admission (TinyLFU-style): cold accesses are counted in a
 * decayed count-min sketch of Morris counters in DRAM; hot keys count in
 * their own record. When the hot class is full, a cold key whose estimate
 * beats the weakest of a few sampled hot keys swaps in for it. Nothing
 * scans cold pages.
 *
 * Durability: logical redo log (put/delete) + shadow-paged checkpoints.
 */
#ifndef SZZ_H
#define SZZ_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "nstore.h"
#include "wal.h"

typedef struct {
    uint32_t vsize;          /* payload bytes per record (fixed)            */
    unsigned band;           /* rank bits per level (default 5)             */
    unsigned leaf_band;      /* rank bits of the leaf level (0 = band): a
                                narrower leaf band gives smaller leaves, so
                                a cache miss reads fewer bytes            */
    size_t   budget;         /* DRAM bytes: hot tier + node cache + indexes */
    double   hot_share;      /* fraction of the budget for the hot class    */
    double   half_life;      /* decay, in lookups (0 = number of records)   */
    uint64_t seed;
    int      sync_every;     /* commit the log every k updates (1 = each)   */
    bool     use_wal;
} szz_config;

typedef struct {
    uint64_t gets, puts, dels, scans;
    uint64_t promotions, demotions, admission_tests;
    uint64_t nodes_visited;
    uint64_t miss_by_level[16];      /* node-store misses by level (15 = hot or >=15) */
} szz_stats;

typedef struct szz szz;

szz  *szz_open(const char *path, const szz_config *cfg, bool create);
void  szz_close(szz *db);                    /* checkpoint, then close      */
void  szz_crash(szz *db);                    /* close with no checkpoint    */
bool  szz_get(szz *db, uint64_t key, void *out);
void  szz_put(szz *db, uint64_t key, const void *val);
bool  szz_del(szz *db, uint64_t key);
/* Visit keys in [lo, hi] in order; stop early if fn returns false.         */
typedef bool (*szz_scan_fn)(void *ctx, uint64_t key, const void *val);
size_t szz_scan(szz *db, uint64_t lo, uint64_t hi, szz_scan_fn fn, void *ctx);
void  szz_checkpoint(szz *db);
void  szz_commit(szz *db);                   /* force the log               */
/* Configure the hot-class capacity (in records) directly. */
void  szz_set_hot_capacity(szz *db, size_t records);
/* Or give the hot tier a share of the DRAM left after fixed overheads
 * (mapping table, sketch, hot index); capacity then tracks the measured
 * bytes per hot record (est_per_record seeds it). */
void  szz_set_hot_share(szz *db, double share, double est_per_record);
/* Let the hot share adapt online (hill-climbing on cold reads per op). */
void  szz_set_adaptive_share(szz *db, bool on);
double szz_hot_share(const szz *db);
size_t szz_hot_capacity(const szz *db);
size_t szz_hot_count(const szz *db);
size_t szz_size(const szz *db);
size_t szz_dram_bytes(const szz *db);        /* everything charged to M     */
const szz_stats *szz_get_stats(const szz *db);
nstore *szz_store(szz *db);
void  szz_reset_stats(szz *db);
bool  szz_validate(szz *db);                 /* full structural check (reads cold pages) */

#endif
