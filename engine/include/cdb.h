/*
 * cdb.h — a storage engine: ordered tree + redo log + record cache.
 *
 * The tree is one of three, on the same node store and with the same log and
 * cache, so that measurements compare trees and nothing else:
 *   CDB_CANON   canonical B-tree (cbt.h)
 *   CDB_PROLLY  Dolt-style prolly tree (cbt.h)
 *   CDB_BTREE   ordinary B+-tree (dbt.h)
 *
 * Record cache: a hash table of single records with frequency-based
 * admission (TinyLFU) and a density gate: a record is cached only if it is
 * hot relative to its page, since otherwise caching the page is cheaper. The
 * cache takes memory only as records are admitted. It never touches the
 * tree's shape: a page's place depends on the data, a record's place in
 * memory on the workload.
 *
 * Durability: every put/delete is logged before it is applied; the log is
 * forced every `sync_every` operations. Recovery opens the last checkpoint
 * and replays the log. Not thread-safe.
 */
#ifndef CDB_H
#define CDB_H

#include "cbt.h"
#include "dbt.h"

typedef enum { CDB_CANON = 0, CDB_PROLLY = 1, CDB_BTREE = 2 } cdb_tree;
typedef struct {
    cdb_tree tree;
    uint64_t seed;
    uint32_t max_val;          /* CDB_BTREE stores exactly this many bytes  */
    uint32_t prolly_target;
    size_t   budget;           /* DRAM for everything                       */
    double   cache_share;      /* most of the free DRAM records may take; 0 = no record cache */
    double   kappa;            /* density gate; 0 = off                     */
    int      sync_every;
    bool     digests;
} cdb_config;
typedef struct { uint64_t hits, promotions, evictions, writebacks, gate_rejects, freq_rejects; } cdb_stats;

typedef struct cdb cdb;
cdb    *cdb_open(const char *path, const cdb_config *cfg, bool create);   /* recovers if needed */
void    cdb_close(cdb *d);                   /* checkpoint, then close      */
void    cdb_crash(cdb *d);                   /* drop everything volatile    */
bool    cdb_get(cdb *d, uint64_t key, void *out, uint32_t *len);
void    cdb_put(cdb *d, uint64_t key, const void *val, uint32_t len);
bool    cdb_del(cdb *d, uint64_t key);
size_t  cdb_scan(cdb *d, uint64_t lo, uint64_t hi, cbt_scan_fn fn, void *ctx);
void    cdb_commit(cdb *d);                  /* force the log               */
void    cdb_checkpoint(cdb *d);
void    cdb_flush_cache(cdb *d);             /* push cached writes into the tree */
void    cdb_root(cdb *d, uint8_t out[CBT_DIGEST]);
size_t  cdb_dram_bytes(const cdb *d);
size_t  cdb_cached(const cdb *d);
nstore *cdb_store(cdb *d);
cbt    *cdb_cbt(cdb *d);                     /* NULL for CDB_BTREE          */
const cdb_stats *cdb_get_stats(const cdb *d);
uint64_t cdb_log_bytes(const cdb *d);

#endif
