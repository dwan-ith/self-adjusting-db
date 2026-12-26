/*
 * hot_index.h — Pluggable DRAM hot-record index vtable for ADSE.
 * Enables the controlled 7-way comparison under identical DiskTree,
 * CostController, WAL, and strict DRAM budget:
 *   HOT_HASH        — Open-addressing hash table + shrinkable slab
 *   HOT_PER_LEAF    — Per-leaf sorted mini-bucket (Bf-Tree / szx style)
 *   HOT_BTREE       — In-memory B+-tree
 *   HOT_TREAP       — Randomized treap
 *   HOT_ZZ_STATIC   — Unbiased 2-rank Zip-Zip Tree
 *   HOT_ZZ_ADAPTIVE — Sampling-fixed Online Adaptive 2-rank Zip-Zip Tree
 *   HOT_ZZ_AUG      — Augmented Adaptive 2-rank Zip-Zip Tree (subtree aggregates + range split/merge)
 */
#ifndef HOT_INDEX_H
#define HOT_INDEX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include "nstore.h"

typedef enum {
    HOT_HASH        = 0,
    HOT_PER_LEAF    = 1,
    HOT_BTREE       = 2,
    HOT_TREAP       = 3,
    HOT_ZZ_STATIC   = 4,
    HOT_ZZ_ADAPTIVE = 5,
    HOT_ZZ_AUG      = 6
} hot_kind;

/* 1-based opaque handle to a resident hot record slot (0 = absent/null). */
typedef uint32_t hot_handle;

/* Per-record metadata header stored in the hot-record slab (24 bytes). */
typedef struct {
    uint64_t key;
    uint32_t owner_leaf;   /* nid_t of owning disk leaf */
    uint32_t leaf_prev;    /* intrusive per-leaf doubly-linked list (0 = head) */
    uint32_t leaf_next;    /* intrusive per-leaf doubly-linked list (0 = tail) */
    uint16_t len;          /* payload length in bytes */
    uint16_t ep;           /* Morris counter epoch */
    uint8_t  lc;           /* 8-bit quarter-doubling Morris counter */
    uint8_t  dirty;        /* 1 if dirty in DRAM */
    uint8_t  wr_ewma;      /* write-ratio EWMA 0..255 */
    uint8_t  in_use;       /* 1 if live slot */
} hot_hdr;

typedef struct {
    uint64_t key;
    uint32_t owner_leaf;
    uint16_t len;
    uint8_t  lc;
    uint16_t ep;
    bool     dirty;
} hot_evicted;

typedef struct {
    uint64_t count;
    uint64_t bytes;
    uint64_t dirty_count;
    double   heat_sum;
} hot_range_agg;

typedef bool (*hot_iter_fn)(void *ctx, hot_handle h, const hot_hdr *hdr, const void *val);

typedef struct hot_index hot_index;

typedef struct {
    const char *name;
    bool        ordered;
    hot_handle (*find)(hot_index *hi, uint64_t key);
    hot_handle (*find_ro)(const hot_index *hi, uint64_t key);
    hot_hdr   *(*hdr)(const hot_index *hi, hot_handle h);
    uint8_t   *(*val)(const hot_index *hi, hot_handle h);
    hot_handle (*insert)(hot_index *hi, uint64_t key, const void *val, uint16_t len,
                         nid_t leaf, uint8_t lc, uint16_t ep, uint8_t wr_ewma, bool dirty);
    bool       (*erase)(hot_index *hi, uint64_t key, hot_evicted *ev, void *val_out);
    bool       (*erase_handle)(hot_index *hi, hot_handle h, hot_evicted *ev, void *val_out);
    size_t     (*sample)(const hot_index *hi, uint64_t *rng, hot_handle *out, size_t k);
    size_t     (*iter_range)(const hot_index *hi, uint64_t lo, uint64_t hi_key,
                             hot_iter_fn fn, void *ctx);
    bool       (*range_summary)(const hot_index *hi, uint64_t lo, uint64_t hi_key,
                                hot_range_agg *out);
    void       (*notify_heat)(hot_index *hi, hot_handle h, double old_rate, double new_rate);
    void       (*shrink_if_needed)(hot_index *hi);
    size_t     (*count)(const hot_index *hi);
    size_t     (*dram_bytes)(const hot_index *hi);
    size_t     (*bytes_per_rec)(const hot_index *hi);
    bool       (*validate)(const hot_index *hi);
    void       (*destroy)(hot_index *hi);
} hot_index_vt;

struct hot_index {
    hot_kind            kind;
    uint32_t            max_val;
    const hot_index_vt *vt;
    void               *impl;
};

/* Factory for all 7 HotIndex implementations */
hot_index *hot_index_create(hot_kind kind, uint32_t max_val, size_t init_cap, uint64_t seed);
const char *hot_kind_name(hot_kind kind);

static inline hot_handle hi_find(hot_index *hi, uint64_t k)         { return hi->vt->find(hi, k); }
static inline hot_handle hi_find_ro(const hot_index *hi, uint64_t k){ return hi->vt->find_ro(hi, k); }
static inline hot_hdr   *hi_hdr(const hot_index *hi, hot_handle h)  { return hi->vt->hdr(hi, h); }
static inline uint8_t   *hi_val(const hot_index *hi, hot_handle h)  { return hi->vt->val(hi, h); }
static inline hot_handle hi_insert(hot_index *hi, uint64_t k, const void *v, uint16_t len,
                                   nid_t leaf, uint8_t lc, uint16_t ep, uint8_t wr, bool dirty) {
    return hi->vt->insert(hi, k, v, len, leaf, lc, ep, wr, dirty);
}
static inline bool hi_erase(hot_index *hi, uint64_t k, hot_evicted *ev, void *vo) {
    return hi->vt->erase(hi, k, ev, vo);
}
static inline bool hi_erase_handle(hot_index *hi, hot_handle h, hot_evicted *ev, void *vo) {
    return hi->vt->erase_handle(hi, h, ev, vo);
}
static inline size_t hi_sample(const hot_index *hi, uint64_t *rng, hot_handle *out, size_t k) {
    return hi->vt->sample(hi, rng, out, k);
}
static inline size_t hi_iter_range(const hot_index *hi, uint64_t lo, uint64_t hi_k,
                                   hot_iter_fn fn, void *ctx) {
    return hi->vt->iter_range(hi, lo, hi_k, fn, ctx);
}
static inline size_t hi_count(const hot_index *hi)        { return hi->vt->count(hi); }
static inline size_t hi_dram_bytes(const hot_index *hi)   { return hi->vt->dram_bytes(hi); }
static inline size_t hi_bytes_per_rec(const hot_index *hi){ return hi->vt->bytes_per_rec(hi); }
static inline bool   hi_is_ordered(const hot_index *hi)   { return hi->vt->ordered; }
static inline bool   hi_validate(const hot_index *hi)     { return hi->vt->validate(hi); }
static inline void   hi_destroy(hot_index *hi)            { if (hi) { hi->vt->destroy(hi); free(hi); } }

/* HOT_HASH only: relocate records out of the last chunks while the slab has at least
 * two chunks of free slots, then release those chunks. moved() is called when the
 * head of a per-leaf list changes handle; the other list links are fixed here. */
void hot_hash_compact(hot_index *hi, void (*moved)(void *ctx, uint32_t leaf, hot_handle now),
                      void *ctx);

#endif /* HOT_INDEX_H */
