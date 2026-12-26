/*
 * adse.h — Adaptive Distribution-Aware Storage Engine (Unified Facade).
 *
 * Unifies:
 *   - Pluggable DiskTree backend (DT_BTREE, DT_CANON, DT_PROLLY, DT_SZX)
 *   - Pluggable HotIndex backend (7 implementations, HOT_HASH .. HOT_ZZ_AUG)
 *   - Pluggable Caching/Placement Policy (Page-Only, Record-Only, Fixed 50/50,
 *     Density-Kappa, Cost-Aware Lagrangian, Cost-Aware + Adaptive Decay)
 *   - Unified top-level logical WAL with strict durability parity
 *   - Exact 100% total DRAM accounting (budget never exceeded)
 *   - Zero double-caching invariant across State 0 (Cold), State 1 (Record),
 *     and State 2 (Page)
 */
#ifndef ADSE_H
#define ADSE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "disk_tree.h"
#include "hot_index.h"

typedef enum {
    POL_PAGE_ONLY        = 0,  /* 100% page cache, record tier disabled */
    POL_RECORD_ONLY      = 1,  /* maximize record tier (minimal page cache) */
    POL_FIXED_50_50      = 2,  /* static 50/50 DRAM split */
    POL_DENSITY_KAPPA    = 3,  /* heuristic density gate (kappa=8, static cap) */
    POL_COST_MODEL       = 4,  /* device-calibrated Lagrangian cost controller */
    POL_MINISIM          = 6,  /* split chosen by miniature simulation (minisim.h) */
    POL_GHOST            = 7,  /* baseline: split moved by ghost-cache hits (ghost.h) */
    POL_MINISIM_3WAY     = 8,  /* WP3: 3-way split (pages, records, digests) by minisim */
    POL_COST_MODEL_ADAPT = 5   /* POL_COST_MODEL + non-stationary decay adaptation */
} adse_policy;

typedef struct {
    dt_kind     disk_tree;
    hot_kind    hot_index;
    adse_policy policy;
    uint32_t    vsize;          /* max (or fixed for DT_BTREE/DT_SZX) value bytes */
    size_t      budget;         /* strict total DRAM byte budget */
    uint64_t    seed;
    int         sync_every;     /* WAL group commit interval */
    bool        use_wal;
    bool        pin_inner;
    bool        digests;        /* for DT_CANON / DT_PROLLY */
    double      kappa;          /* for POL_DENSITY_KAPPA (default 8.0) */
    double      hot_share;      /* cap for static policies (default 0.5 / 0.85) */
    bool        digest_split;   /* WP1: true = enforce separate digest_share cap */
    double      digest_share;   /* WP1: 0..1 share of cacheable DRAM for digest pages */
    bool        digest_pin;     /* WP1: pin all digest sidecar pages in DRAM */
    bool        ackey_rule;     /* POL_GHOST: AC-Key step rule instead of ARC */
    double      half_life;      /* 0 = auto */
    /* Optional device I/O profile override (all > 0 to enable override) */
    double      dev_alpha_r_us, dev_beta_r_b_us;
    double      dev_alpha_w_us, dev_beta_w_b_us;
    bool        calibrate_dev;  /* run 2-size startup I/O probe */
} adse_config;

typedef struct {
    uint64_t gets, puts, dels, scans;
    uint64_t hot_hits, cold_hits;
    uint64_t promotions, demotions, writebacks;
    uint64_t state_0_to_1, state_1_to_2, state_2_to_1;
    uint64_t zero_io_extractions;
    uint64_t admission_rejects, density_rejects, cost_rejects;
    uint64_t double_cache_violations; /* invariant: must ALWAYS be 0 */
    double   lambda_cur;              /* current shadow memory price (us/op/byte) */
    double   rec_dram_pct;
    double   page_dram_pct;
    double   digest_dram_pct;
    double   pred_io_us_per_op;
    uint64_t epoch_len_cur;
    uint64_t decay_switches;
} adse_stats;

typedef struct adse adse;

adse      *adse_open(const char *path, const adse_config *cfg, bool create);
void       adse_close(adse *db);
void       adse_crash(adse *db);
bool       adse_get(adse *db, uint64_t key, void *out, uint32_t *len);
/* Lock-free/shared-read-safe hot-tier lookup (no mutation). Used by adse_mt
 * under a shared reader lock so concurrent threads scale linearly on Zipf skew. */
bool       adse_hot_get_ro(const adse *db, uint64_t key, void *out, uint32_t *len);
void       adse_put(adse *db, uint64_t key, const void *val, uint32_t len);
bool       adse_del(adse *db, uint64_t key);
size_t     adse_scan(adse *db, uint64_t lo, uint64_t hi, dt_scan_fn fn, void *ctx);
void       adse_commit(adse *db);
void       adse_checkpoint(adse *db);
void       adse_flush_hot(adse *db);

size_t     adse_dram_bytes(const adse *db);
size_t     adse_hot_bytes(const adse *db);
size_t     adse_page_bytes(const adse *db);
size_t     adse_hot_count(const adse *db);
size_t     adse_size(const adse *db);
nstore    *adse_store(adse *db);
uint64_t   adse_wal_bytes(const adse *db);
uint64_t   adse_wal_commits(const adse *db);
uint64_t   adse_wal_sync_ns(const adse *db);
const adse_stats *adse_get_stats(const adse *db);
void       adse_reset_stats(adse *db);
void       adse_print_sim(const adse *db);   /* diagnostics: simulated cost per candidate */
bool       adse_validate(adse *db);
uint64_t   adse_shape_hash(adse *db);
void       adse_root_digest(adse *db, uint8_t out[32]);

const char *adse_policy_name(adse_policy p);
const char *adse_dt_name(dt_kind k);

#endif /* ADSE_H */
