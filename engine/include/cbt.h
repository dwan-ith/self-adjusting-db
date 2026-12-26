/*
 * cbt.h — canonical B-tree on the shared node store.
 *
 * The page boundaries of every level are a pure function of the records
 * stored (and a fixed seed), never of the order they arrived in. Two rules:
 *
 *  CBT_CANON   The history-independent partition of Bender, Farach-Colton,
 *              Goodrich and Komlos (PODS 2024), extended to records of
 *              different sizes. A range heavier than one page is cut at its
 *              smallest-hash record among those that leave at least L bytes
 *              on both sides; recurse. With page capacity C and largest
 *              record m, L = (C - m) / 2, so every page holds L..C bytes.
 *  CBT_PROLLY  Dolt-style content-defined chunks: scan left to right, end a
 *              chunk after a record whose key hash falls under a
 *              size-dependent (Weibull) threshold. Child digests are kept
 *              inside inner nodes, as prolly trees do. Baseline.
 *
 * Updates are local. A page is correct iff a test on its own records and the
 * hashes of its two boundary keys passes ("page certificate", see
 * docs/cbt_theory.md); an update re-partitions a window of pages, and widens
 * the window only while a certificate at its edge fails.
 *
 * No log here: the layer above (cdb) owns logging and the record cache.
 * Not thread-safe.
 */
#ifndef CBT_H
#define CBT_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "nstore.h"

typedef enum { CBT_CANON = 0, CBT_PROLLY = 1 } cbt_rule;

typedef struct {
    cbt_rule rule;
    uint64_t seed;
    uint32_t max_val;        /* largest value in bytes; 1..CBT_MAX_VAL       */
    uint32_t prolly_target;  /* Weibull scale in bytes (0 = 4096)            */
    bool     pin_inner;
    bool     digests;        /* maintain SHA-256 page digests                */
} cbt_config;
#define CBT_MAX_VAL 1000u
#define CBT_DIGEST 32

typedef struct {
    uint64_t gets, puts, dels, scans;
    uint64_t windows, window_pages;      /* re-partitions, pages they covered */
    uint64_t widen_left, widen_right;
    uint64_t leaf_changed, inner_changed;/* pages whose contents changed      */
    uint64_t hashed_pages, side_reads, folds;
} cbt_stats;

typedef struct cbt cbt;
typedef bool (*cbt_scan_fn)(void *ctx, uint64_t key, const void *val, uint32_t len);

cbt    *cbt_open(const char *path, const cbt_config *cfg, size_t budget, bool create, uint64_t *ck_lsn);
void    cbt_checkpoint(cbt *t, uint64_t lsn);
void    cbt_close(cbt *t);                   /* no checkpoint: like a crash */
bool    cbt_get(cbt *t, uint64_t key, void *out, uint32_t *len);
void    cbt_put(cbt *t, uint64_t key, const void *val, uint32_t len);
bool    cbt_del(cbt *t, uint64_t key);
size_t  cbt_scan(cbt *t, uint64_t lo, uint64_t hi, cbt_scan_fn fn, void *ctx);
void    cbt_last_leaf(const cbt *t, nid_t *id, int *n);  /* leaf of the last get/put */
bool    cbt_iter_leaf_buf(const cbt *t, const void *buf, cbt_scan_fn fn, void *ctx);

void    cbt_set_budget(cbt *t, size_t budget);
size_t  cbt_dram_bytes(const cbt *t);
size_t  cbt_size(const cbt *t);
int     cbt_height(const cbt *t);
nstore *cbt_store(cbt *t);
const cbt_stats *cbt_get_stats(const cbt *t);
void    cbt_reset_stats(cbt *t);

/* Digest of the whole database; brings page digests up to date. */
void    cbt_root(cbt *t, uint8_t out[CBT_DIGEST]);
typedef void (*cbt_digest_hook)(void *ctx, nid_t sd, uint32_t bytes, bool is_write);
void    cbt_set_digest_hook(cbt *t, cbt_digest_hook fn, void *ctx);

/* ---- comparing two replicas ----
 * The caller plays both sides; `bytes`/`rounds` count what a network would
 * carry. Reports every key whose record differs (av or bv NULL = absent). */
typedef struct { uint64_t bytes, rounds, pages, leaves, keys; } cbt_diff_stats;
typedef void (*cbt_diff_fn)(void *ctx, uint64_t key, const void *av, uint32_t al, const void *bv, uint32_t bl);
void    cbt_diff(cbt *a, cbt *b, cbt_diff_fn fn, void *ctx, cbt_diff_stats *st);

/* Tests: recompute every level's partition from scratch and compare. */
bool    cbt_validate(cbt *t);
/* Tests: check every page by its certificate alone. */
bool    cbt_certify(cbt *t);
/* A digest of boundaries and records, independent of node ids. */
uint64_t cbt_shape(cbt *t);
void    cbt_layout(cbt *t, uint64_t *leaves, uint64_t *inner, uint64_t *leaf_blocks, double *fill);

#endif
