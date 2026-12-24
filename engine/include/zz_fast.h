/*
 * zz_fast.h — Compact 32-Byte Arena-Packed Two-Rank (r1, r2) Zip-Zip Tree
 * ========================================================================
 * Keeps the FULL Gila-Goodrich-Tarjan (WADS 2023) two-rank (r1, r2) Zip-Zip
 * invariant intact while cutting node size from 72 bytes to EXACTLY 32 bytes
 * (2 nodes per 64-byte CPU cache line) via 32-bit slab indices:
 *   key (8B) + val (8B) + left (4B) + right (4B) + rank (4B) + meta (4B) = 32B
 *
 * Where:
 *   rank = (r1 << 24) | r2, with r1 = geo + bias (8 bits), r2 = uniform (24 bits)
 *   meta = geo:6 | bias:6 | lc:6 | ep:14
 *
 * Learned mode uses pre-sampled Morris log-counters (sample_mask checked BEFORE
 * reading meta, so 87.5%-93.75% of lookups never touch meta or write to nodes)
 * and incremental amortized decay (no stop-the-world 1M-key DFS sweeps).
 */
#ifndef ZZ_FAST_H
#define ZZ_FAST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    ZZF_ZIP = 0,         /* r = (geo, 0)              — 1-rank ablation */
    ZZF_ZIPZIP = 1,      /* r = (geo, r2)             — 2-rank unbiased */
    ZZF_BIASED = 2,      /* r = (geo + bias, r2)      — offline oracle  */
    ZZF_LEARNED = 3      /* r = (geo + bias(t), r2)   — online sampled  */
} zzf_mode_t;

/* Exactly 32 bytes: 2 nodes per 64-byte CPU cache line. */
typedef struct {
    uint64_t key;
    uint64_t val;
    uint32_t left;       /* 0 = NULL; 1-based arena index */
    uint32_t right;
    uint32_t rank;       /* (r1 << 24) | r2 */
    uint32_t meta;       /* geo:6 | bias:6 | lc:6 | ep:14 */
} zzf_node;

typedef struct {
    uint64_t lookups;
    uint64_t visited;
    uint64_t restructures;
    uint64_t counter_writes;
    uint64_t demotions;
} zzf_stats;

typedef struct {
    zzf_node  *pool;     /* 1-based contiguous arena; pool[0] unused */
    uint32_t   cap;
    uint32_t   used;     /* next slot to allocate */
    uint32_t   free_head;/* 0 = empty; freelist via pool[id].right */
    uint32_t   root;
    uint32_t   size;
    zzf_mode_t mode;
    uint64_t   rng;
    uint32_t   sample_mask;      /* mean skip = sample_mask + 1 (0 = always) */
    uint32_t   sample_countdown; /* oblivious geometric skip countdown */
    uint64_t   epoch_len;
    uint64_t   epoch_left;
    uint32_t   epoch;
    int        log_offset;
    uint32_t   decay_cursor;  /* incremental O(1) decay cursor in arena */
    uint8_t    max_bias;
    uint8_t    slack;
    zzf_stats  st;
} zzf_tree;

void      zzf_init(zzf_tree *t, zzf_mode_t mode, size_t reserve_n, uint64_t seed, double half_life);
void      zzf_destroy(zzf_tree *t);
bool      zzf_insert(zzf_tree *t, uint64_t key, uint64_t val, double weight);
bool      zzf_delete(zzf_tree *t, uint64_t key, uint64_t *out_val);
bool      zzf_find(zzf_tree *t, uint64_t key, uint64_t *out);
bool      zzf_find_ro(const zzf_tree *t, uint64_t key, uint64_t *out);
bool      zzf_validate(const zzf_tree *t);

#endif /* ZZ_FAST_H */
