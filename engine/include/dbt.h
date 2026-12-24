/*
 * dbt.h — disk B+-tree baseline on the same node store, redo log and
 * checkpoints as szz: 4 KB nodes (one block each), leaf chaining for range
 * scans, no merge on delete (as in most production B-trees).
 *
 * tt — 2-Tree re-implementation (Zhou et al., CIDR 2023): a DRAM hot
 * record store (CLOCK eviction, sampled promotion with probability p) over
 * a cold dbt. Records MOVE: promotion deletes from the cold tree, eviction
 * re-inserts into it. Hot records are written out at each checkpoint.
 */
#ifndef DBT_H
#define DBT_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "nstore.h"

typedef struct dbt dbt;
typedef bool (*dbt_scan_fn)(void *ctx, uint64_t key, const void *val);

dbt   *dbt_open(const char *path, uint32_t vsize, size_t budget, bool use_wal, int sync_every, bool create);
void   dbt_close(dbt *t);
void   dbt_crash(dbt *t);
bool   dbt_get(dbt *t, uint64_t key, void *out);
void   dbt_put(dbt *t, uint64_t key, const void *val);
bool   dbt_del(dbt *t, uint64_t key);
size_t dbt_scan(dbt *t, uint64_t lo, uint64_t hi, dbt_scan_fn fn, void *ctx);
void   dbt_checkpoint(dbt *t);
void   dbt_set_budget(dbt *t, size_t budget);
void   dbt_pin_inner(dbt *t, bool on);      /* keep every inner node resident */
size_t dbt_dram_bytes(const dbt *t);
void   dbt_last_leaf(const dbt *t, nid_t *id, int *n);   /* leaf of the last get/put */
bool   dbt_iter_leaf_buf(const dbt *t, const void *buf, dbt_scan_fn fn, void *ctx);
size_t dbt_size(const dbt *t);
nstore *dbt_store(dbt *t);
bool   dbt_validate(dbt *t);

typedef struct tt tt;
tt    *tt_open(const char *path, uint32_t vsize, size_t budget, double hot_share, double p,
               bool use_wal, int sync_every, bool create, uint64_t seed);
void   tt_close(tt *t);
bool   tt_get(tt *t, uint64_t key, void *out);
void   tt_put(tt *t, uint64_t key, const void *val);
bool   tt_del(tt *t, uint64_t key);
size_t tt_scan(tt *t, uint64_t lo, uint64_t hi, dbt_scan_fn fn, void *ctx);
void   tt_checkpoint(tt *t);
size_t tt_dram_bytes(const tt *t);
nstore *tt_store(tt *t);
uint64_t tt_migrations(const tt *t);

#endif
