/*
 * zzt.h — Track A Disk Engine: True 2-Rank (r1, r2) Biased Zip-Zip DRAM Core
 *         over 4 KB Disk B+-Tree Leaves (nstore + wal)
 *
 * Keeps the genuine two-rank (r1 = geo + bias(t), r2) Biased Zip-Zip Tree
 * as the pinned DRAM hot record tier:
 *   - Inclusive clean copies: promotion reads cold disk page (0 disk writes);
 *     clean eviction drops from Zip-Zip tier (0 disk writes); dirty eviction
 *     and checkpoints write back to cold disk leaves.
 *   - TinyLFU frequency sketch + rank-driven victim selection: when full,
 *     samples 8 slots in the Zip-Zip arena and evicts the lowest-rank victim
 *     only if the incoming key is hotter.
 *   - Strict DRAM accounting: Zip-Zip arena + payload slab + sketch bytes are
 *     subtracted from the cold disk page-cache budget.
 */
#ifndef ZZT_H
#define ZZT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "dbt.h"

typedef struct zzt zzt;

typedef struct {
    uint64_t gets, puts, dels, scans;
    uint64_t hot_hits, promotions, demotions, writebacks;
    uint64_t admission_rejects;
} zzt_stats;

zzt    *zzt_open(const char *path, uint32_t vsize, size_t budget, double hot_share,
                 bool use_wal, int sync_every, bool create, uint64_t seed);
void    zzt_close(zzt *db);
void    zzt_crash(zzt *db);
bool    zzt_get(zzt *db, uint64_t key, void *out);
void    zzt_put(zzt *db, uint64_t key, const void *val);
bool    zzt_del(zzt *db, uint64_t key);
size_t  zzt_scan(zzt *db, uint64_t lo, uint64_t hi, dbt_scan_fn fn, void *ctx);
void    zzt_commit(zzt *db);
void    zzt_checkpoint(zzt *db);
size_t  zzt_dram_bytes(const zzt *db);
nstore *zzt_store(zzt *db);
uint64_t zzt_wal_bytes(const zzt *db);
uint64_t zzt_wal_commits(const zzt *db);
const zzt_stats *zzt_get_stats(const zzt *db);
void    zzt_reset_stats(zzt *db);

#endif /* ZZT_H */
