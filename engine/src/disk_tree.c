/*
 * disk_tree.c — Unified persistent tree backend wrapper (dbt, cbt, szx).
 */
#include "disk_tree.h"
#include "dbt.h"
#include "cbt.h"
#include "szx.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct disk_tree {
    dt_config cfg;
    dbt      *b;
    cbt      *c;
    szx      *x;
};

disk_tree *dt_open(const char *path, const dt_config *cfg, bool create, uint64_t *ck_lsn) {
    disk_tree *dt = (disk_tree *)calloc(1, sizeof *dt);
    if (!dt) abort();
    dt->cfg = *cfg;
    if (ck_lsn) *ck_lsn = 0;

    switch (cfg->kind) {
    case DT_BTREE:
        /* Top-level adse owns the WAL, so open underlying tree with use_wal=false */
        dt->b = dbt_open(path, cfg->max_val, cfg->budget, false, 1, create);
        if (!dt->b) { free(dt); return NULL; }
        if (cfg->pin_inner) dbt_pin_inner(dt->b, true);
        dbt_set_budget(dt->b, cfg->budget);
        break;
    case DT_CANON:
    case DT_PROLLY: {
        cbt_config cc = {0};
        cc.rule = (cfg->kind == DT_CANON) ? CBT_CANON : CBT_PROLLY;
        cc.seed = cfg->seed ? cfg->seed : 42;
        cc.max_val = cfg->max_val;
        cc.prolly_target = cfg->prolly_target;
        cc.pin_inner = cfg->pin_inner;
        cc.digests = cfg->digests;
        dt->c = cbt_open(path, &cc, cfg->budget, create, ck_lsn);
        if (!dt->c) { free(dt); return NULL; }
        break;
    }
    case DT_SZX: {
        szx_config sc = {0};
        sc.vsize = cfg->max_val;
        sc.band = cfg->szx_band ? cfg->szx_band : 6;
        sc.leaf_band = cfg->szx_leaf_band ? cfg->szx_leaf_band : 5;
        sc.budget = cfg->budget;
        sc.seed = cfg->seed ? cfg->seed : 42;
        sc.use_wal = false;
        sc.sync_every = 1;
        sc.pin_inner = cfg->pin_inner;
        sc.rank_tier = false;
        sc.kappa = 0.0;
        dt->x = szx_open(path, &sc, create);
        if (!dt->x) { free(dt); return NULL; }
        /* Disable szx's internal record tier: adse owns the unified record tier */
        szx_set_hot_capacity(dt->x, 0);
        break;
    }
    default:
        fprintf(stderr, "disk_tree: unknown kind %d\n", (int)cfg->kind);
        abort();
    }
    return dt;
}

void dt_checkpoint(disk_tree *dt, uint64_t lsn) {
    if (dt->b) dbt_checkpoint(dt->b);
    else if (dt->c) cbt_checkpoint(dt->c, lsn);
    else if (dt->x) szx_checkpoint(dt->x);
}

void dt_crash(disk_tree *dt) {
    if (!dt) return;
    if (dt->b) dbt_crash(dt->b);
    else if (dt->c) cbt_close(dt->c);
    else if (dt->x) szx_crash(dt->x);
    free(dt);
}

void dt_close(disk_tree *dt) {
    if (!dt) return;
    if (dt->b) dbt_close(dt->b);
    else if (dt->c) { cbt_checkpoint(dt->c, 0); cbt_close(dt->c); }
    else if (dt->x) szx_close(dt->x);
    free(dt);
}

static void fill_leaf_info(disk_tree *dt, uint64_t misses_before, dt_leaf_info *info) {
    if (!info) return;
    nid_t lid = 0; int ln = 0;
    if (dt->b) dbt_last_leaf(dt->b, &lid, &ln);
    else if (dt->c) cbt_last_leaf(dt->c, &lid, &ln);
    else if (dt->x) szx_last_leaf(dt->x, &lid, &ln);
    nstore *ns = dt_store(dt);
    info->leaf_id = lid;
    info->leaf_recs = ln;
    info->leaf_bytes = lid ? ns_bytes(ns, lid) : 0;
    info->was_cached = (ns_get_stats(ns)->misses == misses_before);
}

bool dt_get(disk_tree *dt, uint64_t key, void *out, uint32_t *len, dt_leaf_info *info) {
    uint64_t m0 = ns_get_stats(dt_store(dt))->misses;
    bool found = false;
    if (dt->b) {
        found = dbt_get(dt->b, key, out);
        if (found && len) *len = dt->cfg.max_val;
    } else if (dt->c) {
        found = cbt_get(dt->c, key, out, len);
    } else if (dt->x) {
        found = szx_get(dt->x, key, out);
        if (found && len) *len = dt->cfg.max_val;
    }
    fill_leaf_info(dt, m0, info);
    return found;
}

void dt_put(disk_tree *dt, uint64_t key, const void *val, uint32_t len, dt_leaf_info *info) {
    uint64_t m0 = ns_get_stats(dt_store(dt))->misses;
    if (dt->b) {
        dbt_put(dt->b, key, val);
    } else if (dt->c) {
        cbt_put(dt->c, key, val, len);
    } else if (dt->x) {
        szx_put(dt->x, key, val);
    }
    fill_leaf_info(dt, m0, info);
}

bool dt_del(disk_tree *dt, uint64_t key, nid_t *leaf_out) {
    bool ok = false;
    if (dt->b) {
        ok = dbt_del(dt->b, key);
        if (leaf_out) { int ln; dbt_last_leaf(dt->b, leaf_out, &ln); }
    } else if (dt->c) {
        ok = cbt_del(dt->c, key);
        if (leaf_out) { int ln; cbt_last_leaf(dt->c, leaf_out, &ln); }
    } else if (dt->x) {
        ok = szx_del(dt->x, key);
        if (leaf_out) { int ln; szx_last_leaf(dt->x, leaf_out, &ln); }
    }
    return ok;
}

typedef struct { dt_scan_fn fn; void *ctx; uint32_t vs; } fixed_scan_wrap;
static bool fixed_scan_cb(void *c, uint64_t key, const void *val) {
    fixed_scan_wrap *w = (fixed_scan_wrap *)c;
    return w->fn(w->ctx, key, val, w->vs);
}

size_t dt_scan(disk_tree *dt, uint64_t lo, uint64_t hi, dt_scan_fn fn, void *ctx) {
    if (dt->c) return cbt_scan(dt->c, lo, hi, fn, ctx);
    fixed_scan_wrap w = {fn, ctx, dt->cfg.max_val};
    if (dt->b) return dbt_scan(dt->b, lo, hi, fixed_scan_cb, &w);
    if (dt->x) return szx_scan(dt->x, lo, hi, fixed_scan_cb, &w);
    return 0;
}

bool dt_iter_leaf_buf(const disk_tree *dt, const void *buf, dt_scan_fn fn, void *ctx) {
    if (dt->c) return cbt_iter_leaf_buf(dt->c, buf, fn, ctx);
    fixed_scan_wrap w = {fn, ctx, dt->cfg.max_val};
    if (dt->b) return dbt_iter_leaf_buf(dt->b, buf, fixed_scan_cb, &w);
    if (dt->x) return szx_iter_leaf_buf(dt->x, buf, fixed_scan_cb, &w);
    return false;
}

bool dt_boost_leaf(disk_tree *dt, nid_t leaf_id, uint64_t sample_key, unsigned weight) {
    nstore *ns = dt_store(dt);
    if (leaf_id && leaf_id < ns_node_slots(ns)) {
        if (ns_is_cached(ns, leaf_id)) {
            ns_set_clock_weight(ns, leaf_id, weight);
            return true;
        }
    }
    /* Leaf not cached: perform a lightweight lookup on sample_key to load it cleanly */
    uint8_t dummy[1024];
    void *dst = dt->cfg.max_val <= sizeof(dummy) ? (void *)dummy : malloc(dt->cfg.max_val);
    uint32_t l = 0;
    dt_leaf_info info = {0};
    dt_get(dt, sample_key, dst, &l, &info);
    if (dst != (void *)dummy) free(dst);
    if (info.leaf_id) {
        ns_set_clock_weight(ns, info.leaf_id, weight);
        return true;
    }
    return false;
}

void dt_set_budget(disk_tree *dt, size_t budget) {
    if (dt->b) dbt_set_budget(dt->b, budget);
    else if (dt->c) cbt_set_budget(dt->c, budget);
    else if (dt->x) {
        nstore *ns = szx_store(dt->x);
        size_t ov = ns_overhead_bytes(ns);
        ns_set_budget(ns, budget > ov ? budget - ov : 0);
    }
}

size_t dt_dram_bytes(const disk_tree *dt) {
    if (dt->b) return dbt_dram_bytes(dt->b);
    if (dt->c) return cbt_dram_bytes(dt->c);
    if (dt->x) return szx_dram_bytes(dt->x);
    return 0;
}

size_t dt_size(const disk_tree *dt) {
    if (dt->b) return dbt_size(dt->b);
    if (dt->c) return cbt_size(dt->c);
    if (dt->x) return szx_size(dt->x);
    return 0;
}

nstore *dt_store(disk_tree *dt) {
    if (dt->b) return dbt_store(dt->b);
    if (dt->c) return cbt_store(dt->c);
    if (dt->x) return szx_store(dt->x);
    return NULL;
}

bool dt_validate(disk_tree *dt) {
    if (dt->b) return dbt_validate(dt->b);
    if (dt->c) return cbt_validate(dt->c);
    if (dt->x) return szx_validate(dt->x);
    return false;
}

uint64_t dt_shape_hash(disk_tree *dt) {
    if (dt->c) return cbt_shape(dt->c);
    if (dt->x) return szx_shape_hash(dt->x);
    return 0;
}

void dt_root_digest(disk_tree *dt, uint8_t out[32]) {
    if (dt->c) cbt_root(dt->c, out);
    else memset(out, 0, 32);
}

void dt_set_digest_hook(disk_tree *dt, dt_digest_hook fn, void *ctx) {
    if (dt->c) cbt_set_digest_hook(dt->c, fn, ctx);
}
