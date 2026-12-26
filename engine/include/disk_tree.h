/*
 * disk_tree.h — Uniform persistent tree backend vtable for ADSE.
 * Wraps DISK_BTREE (dbt.c), DISK_CANON (cbt.c), DISK_PROLLY (cbt.c), and
 * DISK_SZX (szx.c) behind identical operations, DRAM accounting, and zero-I/O
 * evicted-leaf inspection.
 */
#ifndef DISK_TREE_H
#define DISK_TREE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "nstore.h"

typedef enum {
    DT_BTREE  = 0,   /* 4 KB disk B+-tree (dbt.c) */
    DT_CANON  = 1,   /* 4 KB canonical B-tree (cbt.c, PODS '24) */
    DT_PROLLY = 2,   /* Content-defined prolly tree (cbt.c) */
    DT_SZX    = 3    /* Variable-extent stratified zip tree (szx.c, record tier off) */
} dt_kind;

typedef struct {
    nid_t    leaf_id;
    int      leaf_recs;
    uint32_t leaf_bytes;
    bool     was_cached;
} dt_leaf_info;

typedef bool (*dt_scan_fn)(void *ctx, uint64_t key, const void *val, uint32_t len);

typedef struct {
    dt_kind  kind;
    uint32_t max_val;
    uint64_t seed;
    uint32_t prolly_target;
    unsigned szx_band;
    unsigned szx_leaf_band;
    size_t   budget;
    bool     pin_inner;
    bool     digests;
} dt_config;

typedef struct disk_tree disk_tree;

disk_tree *dt_open(const char *path, const dt_config *cfg, bool create, uint64_t *ck_lsn);
void       dt_checkpoint(disk_tree *dt, uint64_t lsn);
void       dt_crash(disk_tree *dt);
void       dt_close(disk_tree *dt);

bool       dt_get(disk_tree *dt, uint64_t key, void *out, uint32_t *len, dt_leaf_info *info);
void       dt_put(disk_tree *dt, uint64_t key, const void *val, uint32_t len, dt_leaf_info *info);
bool       dt_del(disk_tree *dt, uint64_t key, nid_t *leaf_out);
size_t     dt_scan(disk_tree *dt, uint64_t lo, uint64_t hi, dt_scan_fn fn, void *ctx);

/* Parse an already-in-memory leaf buffer (e.g., inside ns_evict_hook) without
 * touching nstore. Returns false if buf is an inner node. */
bool       dt_iter_leaf_buf(const disk_tree *dt, const void *buf, dt_scan_fn fn, void *ctx);

/* Bring leaf into page cache (if not resident) and boost its GCLOCK weight. */
bool       dt_boost_leaf(disk_tree *dt, nid_t leaf_id, uint64_t sample_key, unsigned weight);

void       dt_set_budget(disk_tree *dt, size_t budget);
size_t     dt_dram_bytes(const disk_tree *dt);
size_t     dt_size(const disk_tree *dt);
nstore    *dt_store(disk_tree *dt);
bool       dt_validate(disk_tree *dt);
uint64_t   dt_shape_hash(disk_tree *dt);
void       dt_root_digest(disk_tree *dt, uint8_t out[32]);
typedef void (*dt_digest_hook)(void *ctx, nid_t sd, uint32_t bytes, bool is_write);
void       dt_set_digest_hook(disk_tree *dt, dt_digest_hook fn, void *ctx);

#endif /* DISK_TREE_H */
