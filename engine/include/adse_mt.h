/*
 * adse_mt.h — Thread-Safe Sharded Concurrent ADSE Storage Engine (Phase 5).
 *
 * Architecture:
 *   - Range-partitions the 64-bit key space across P independent shards
 *     (each owning an adse instance, direct-I/O file handle, and plat_rwlock_t)
 *     so cold NVMe reads and writes execute concurrently across all P shards.
 *   - Hot-cache read fast path acquires ONLY a shared reader lock (rdlock) and
 *     serves via adse_hot_get_ro(), sampling 1/16 hits via trywrlock for
 *     frequency updates — achieving near-linear scaling even on skewed Zipf 1.2!
 *   - Ordered range scans walk overlapping shards in exact sorted key order.
 *   - Global DRAM budget M is strictly enforced across all shards.
 */
#ifndef ADSE_MT_H
#define ADSE_MT_H

#include "adse.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct adse_mt adse_mt;

typedef struct {
    adse_config base;
    uint32_t    n_shards;       /* number of range shards (default 16) */
    uint64_t    key_space_max;  /* upper bound for even range partitioning (0 = auto 2^24) */
} adse_mt_config;

typedef struct {
    uint64_t gets, puts, dels, scans;
    uint64_t fast_hot_hits;
    uint64_t reads, read_bytes, writes, write_bytes;
    uint64_t wal_bytes, wal_commits;
    size_t   dram_bytes;
} adse_mt_stats;

adse_mt *adse_mt_open(const char *path_prefix, const adse_mt_config *cfg, bool create);
void     adse_mt_close(adse_mt *db);
void     adse_mt_crash(adse_mt *db);
bool     adse_mt_get(adse_mt *db, uint64_t key, void *out, uint32_t *len, uint64_t *tls_rng);
void     adse_mt_put(adse_mt *db, uint64_t key, const void *val, uint32_t len);
bool     adse_mt_del(adse_mt *db, uint64_t key);
size_t   adse_mt_scan(adse_mt *db, uint64_t lo, uint64_t hi, dt_scan_fn fn, void *ctx);
void     adse_mt_checkpoint(adse_mt *db);
void     adse_mt_get_stats(adse_mt *db, adse_mt_stats *out);
void     adse_mt_reset_stats(adse_mt *db);
size_t   adse_mt_dram_bytes(adse_mt *db);
bool     adse_mt_validate(adse_mt *db);

#endif /* ADSE_MT_H */
