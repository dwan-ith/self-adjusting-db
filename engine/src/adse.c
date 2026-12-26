/*
 * adse.c — Adaptive Distribution-Aware Storage Engine (Unified Facade).
 */
#include "adse.h"
#include "cost_ctrl.h"
#include "freq_est.h"
#include "wal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct adse {
    adse_config cfg;
    disk_tree  *dt;
    hot_index  *hi;
    freq_est   *fe;
    cost_ctrl  *cc;
    wal        *w;
    bool        replaying;
    bool        dirty_since_root;
    int         unsynced;
    uint8_t    *tmpv;
    adse_stats  st;
};

static char *suffixed(const char *p, const char *suf) {
    char *s = (char *)malloc(strlen(p) + strlen(suf) + 1);
    if (!s) abort();
    strcpy(s, p); strcat(s, suf);
    return s;
}

static void adse_log(adse *db, int op, uint64_t key, const void *val, uint32_t len) {
    if (!db->w || db->replaying) return;
    wal_append(db->w, op, key, val, op == WAL_PUT ? len : 0);
    if (++db->unsynced >= db->cfg.sync_every) {
        wal_commit(db->w);
        db->unsynced = 0;
    }
}

static void adse_redo(void *ctx, int op, uint64_t key, const void *val, uint32_t len) {
    adse *db = (adse *)ctx;
    if (op == WAL_PUT) adse_put(db, key, val, len);
    else if (op == WAL_DEL) adse_del(db, key);
}

adse *adse_open(const char *path, const adse_config *cfg, bool create) {
    adse *db = (adse *)calloc(1, sizeof *db);
    if (!db) abort();
    db->cfg = *cfg;
    if (!db->cfg.vsize) db->cfg.vsize = 120;
    if (db->cfg.sync_every < 1) db->cfg.sync_every = 1;
    if (!db->cfg.seed) db->cfg.seed = 42;
    db->tmpv = (uint8_t *)calloc(1, db->cfg.vsize);
    if (!db->tmpv) abort();

    dt_config dc = {0};
    dc.kind = db->cfg.disk_tree;
    dc.max_val = db->cfg.vsize;
    dc.seed = db->cfg.seed;
    dc.budget = db->cfg.budget;
    dc.pin_inner = db->cfg.pin_inner;
    dc.digests = db->cfg.digests;

    uint64_t ck_lsn = 0;
    db->dt = dt_open(path, &dc, create, &ck_lsn);
    if (!db->dt) { free(db->tmpv); free(db); return NULL; }

    nstore *ns = dt_store(db->dt);
    if (db->cfg.dev_alpha_r_us > 0.0 && db->cfg.dev_beta_r_b_us > 0.0) {
        ns_set_device_model(ns, db->cfg.dev_alpha_r_us, db->cfg.dev_beta_r_b_us,
                            db->cfg.dev_alpha_w_us > 0 ? db->cfg.dev_alpha_w_us : db->cfg.dev_alpha_r_us * 1.25,
                            db->cfg.dev_beta_w_b_us > 0 ? db->cfg.dev_beta_w_b_us : db->cfg.dev_beta_r_b_us * 0.8);
    } else if (db->cfg.calibrate_dev && !create) {
        ns_calibrate_device(ns);
    }

    size_t est_recs = db->cfg.budget / (size_t)(sizeof(hot_hdr) + db->cfg.vsize + 32u);
    if (est_recs < 64) est_recs = 64;
    db->hi = hot_index_create(db->cfg.hot_index, db->cfg.vsize, est_recs, db->cfg.seed);
    /* Page table, pinned inner nodes and headers take about half the budget, so at most
     * est_recs / 2 records are ever cached: size the sketch for those. The Lagrangian
     * policies keep their original decay horizon. */
    bool lagr = db->cfg.policy == POL_COST_MODEL || db->cfg.policy == POL_COST_MODEL_ADAPT;
    double hl = db->cfg.half_life >= 1024.0 ? db->cfg.half_life : (double)est_recs * (lagr ? 8.0 : 4.0);
    db->fe = fe_create(est_recs / 2, hl, db->cfg.policy == POL_COST_MODEL_ADAPT, db->cfg.seed);
    db->cc = cc_create(&db->cfg, db->dt, db->hi, db->fe, &db->st);

    if (db->cfg.use_wal) {
        char *wp = suffixed(path, ".wal");
        db->w = wal_open(wp, create);
        free(wp);
        if (!create && db->w) {
            db->replaying = true;
            wal_replay(db->w, ck_lsn, adse_redo, db);
            db->replaying = false;
        }
    }
    cc_refresh_budget(db->cc);
    adse_reset_stats(db);
    return db;
}

void adse_commit(adse *db) {
    if (db->w) {
        wal_commit(db->w);
        db->unsynced = 0;
    }
}

void adse_flush_hot(adse *db) {
    cc_flush_dirty(db->cc);
}

void adse_checkpoint(adse *db) {
    adse_commit(db);
    cc_flush_dirty(db->cc);
    dt_checkpoint(db->dt, db->w ? wal_lsn(db->w) : 0);
    if (db->w) wal_truncate(db->w);
}

void adse_crash(adse *db) {
    if (!db) return;
    cc_destroy(db->cc);
    fe_destroy(db->fe);
    hi_destroy(db->hi);
    dt_crash(db->dt);
    if (db->w) wal_close(db->w);
    free(db->tmpv);
    free(db);
}

void adse_close(adse *db) {
    if (!db) return;
    adse_checkpoint(db);
    adse_crash(db);
}

bool adse_hot_get_ro(const adse *db, uint64_t key, void *out, uint32_t *len) {
    if (db->cfg.policy == POL_PAGE_ONLY) return false;
    hot_handle h = hi_find_ro(db->hi, key);
    if (!h) return false;
    const hot_hdr *hd = hi_hdr(db->hi, h);
    if (out) memcpy(out, hi_val(db->hi, h), hd->len);
    if (len) *len = hd->len;
    return true;
}

bool adse_get(adse *db, uint64_t key, void *out, uint32_t *len) {
    db->st.gets++;
    if (db->cfg.policy != POL_PAGE_ONLY) {
        hot_handle h = hi_find(db->hi, key);
        if (h) {
            hot_hdr *hd = hi_hdr(db->hi, h);
            if (out) memcpy(out, hi_val(db->hi, h), hd->len);
            if (len) *len = hd->len;
            db->st.hot_hits++;
            cc_on_hot_hit(db->cc, h, false);
            cc_tick(db->cc, key, true);
            return true;
        }
    }

    uint32_t l = 0;
    dt_leaf_info info = {0};
    void *dst = out ? out : db->tmpv;
    bool found = dt_get(db->dt, key, dst, &l, &info);
    cc_drain_pending(db->cc);
    if (found) {
        db->st.cold_hits++;
        if (len) *len = l;
        cc_on_cold_access(db->cc, &info, key, dst, l, false);
    }
    cc_tick(db->cc, key, false);
    return found;
}

void adse_put(adse *db, uint64_t key, const void *val, uint32_t len) {
    if (len > db->cfg.vsize) {
        fprintf(stderr, "adse: value length %u exceeds max %u\n", len, db->cfg.vsize);
        abort();
    }
    db->st.puts++;
    db->dirty_since_root = true;
    adse_log(db, WAL_PUT, key, val, len);

    if (db->cfg.policy != POL_PAGE_ONLY) {
        hot_handle h = hi_find(db->hi, key);
        if (h) {
            hot_hdr *hd = hi_hdr(db->hi, h);
            memcpy(hi_val(db->hi, h), val, len);
            hd->len = (uint16_t)len;
            bool was_dirty = hd->dirty != 0;
            hd->dirty = 1;
            if (!was_dirty && db->hi->vt->notify_heat)
                db->hi->vt->notify_heat(db->hi, h, -1.0, -1.0);
            db->st.hot_hits++;
            if (!db->replaying) {
                cc_on_hot_hit(db->cc, h, true);
                cc_tick(db->cc, key, true);
            }
            return;
        }
    }

    dt_leaf_info info = {0};
    dt_put(db->dt, key, val, len, &info);
    cc_drain_pending(db->cc);
    if (!db->replaying) {
        cc_on_cold_access(db->cc, &info, key, val, len, true);
        cc_tick(db->cc, key, false);
    }
}

bool adse_del(adse *db, uint64_t key) {
    db->st.dels++;
    db->dirty_since_root = true;
    adse_log(db, WAL_DEL, key, NULL, 0);
    if (db->cfg.policy != POL_PAGE_ONLY) {
        cc_evict_key(db->cc, key, false);
    }
    nid_t lid = 0;
    bool ok = dt_del(db->dt, key, &lid);
    cc_drain_pending(db->cc);
    return ok;
}

typedef struct { uint64_t key; hot_handle h; } dirty_ent;
typedef struct { dirty_ent *arr; size_t n, cap; } dirty_vec;
static bool collect_dirty_range(void *c, hot_handle h, const hot_hdr *hd, const void *v) {
    (void)v;
    if (!hd->dirty) return true;
    dirty_vec *dv = (dirty_vec *)c;
    if (dv->n == dv->cap) {
        dv->cap = dv->cap ? dv->cap * 2u : 32u;
        dv->arr = (dirty_ent *)realloc(dv->arr, dv->cap * sizeof *dv->arr);
        if (!dv->arr) abort();
    }
    dv->arr[dv->n++] = (dirty_ent){hd->key, h};
    return true;
}

typedef struct {
    adse      *db;
    dt_scan_fn fn;
    void      *ctx;
    bool       skip_hot;       /* true when range_summary proved 0 dirty hot records in [lo, hi] */
    bool       use_cursor;     /* true when ordered HotIndex pre-collected dirty records */
    dirty_ent *dirty_arr;
    size_t     dirty_n, dirty_pos;
} scan_wrap;

static bool adse_scan_cb(void *c, uint64_t key, const void *val, uint32_t len) {
    scan_wrap *w = (scan_wrap *)c;
    adse *db = w->db;
    if (!w->skip_hot && db->cfg.policy != POL_PAGE_ONLY && hi_count(db->hi) > 0) {
        if (w->use_cursor) {
            while (w->dirty_pos < w->dirty_n && w->dirty_arr[w->dirty_pos].key < key) w->dirty_pos++;
            if (w->dirty_pos < w->dirty_n && w->dirty_arr[w->dirty_pos].key == key) {
                hot_handle h = w->dirty_arr[w->dirty_pos++].h;
                const hot_hdr *hd = hi_hdr(db->hi, h);
                return w->fn(w->ctx, key, hi_val(db->hi, h), hd->len);
            }
        } else {
            hot_handle h = hi_find_ro(db->hi, key);
            if (h) {
                const hot_hdr *hd = hi_hdr(db->hi, h);
                if (hd->dirty) return w->fn(w->ctx, key, hi_val(db->hi, h), hd->len);
            }
        }
    }
    return w->fn(w->ctx, key, val, len);
}

size_t adse_scan(adse *db, uint64_t lo, uint64_t hi, dt_scan_fn fn, void *ctx) {
    db->st.scans++;
    scan_wrap w = {db, fn, ctx, false, false, NULL, 0, 0};
    dirty_vec dv = {0};

    if (db->cfg.policy != POL_PAGE_ONLY && hi_count(db->hi) > 0) {
        hot_range_agg agg;
        if (db->hi->vt->range_summary && db->hi->vt->range_summary(db->hi, lo, hi, &agg)) {
            if (agg.dirty_count == 0) w.skip_hot = true;
        }
        if (!w.skip_hot && hi_is_ordered(db->hi)) {
            hi_iter_range(db->hi, lo, hi, collect_dirty_range, &dv);
            w.use_cursor = true;
            w.dirty_arr = dv.arr;
            w.dirty_n = dv.n;
            if (dv.n == 0) w.skip_hot = true;
        }
    }

    size_t cnt = dt_scan(db->dt, lo, hi, adse_scan_cb, &w);
    free(dv.arr);
    cc_drain_pending(db->cc);
    if (cnt > 0) {
        dt_leaf_info info = {0};
        uint8_t dummy[1024];
        void *dst = db->cfg.vsize <= sizeof(dummy) ? (void *)dummy : db->tmpv;
        uint32_t l = 0;
        if (dt_get(db->dt, lo, dst, &l, &info) && info.leaf_id) {
            cc_on_scan_leaf(db->cc, info.leaf_id);
        }
    }
    return cnt;
}

size_t adse_dram_bytes(const adse *db) {
    return dt_dram_bytes(db->dt) + hi_dram_bytes(db->hi) + fe_dram_bytes(db->fe)
         + cc_dram_bytes(db->cc) + sizeof(adse) + db->cfg.vsize;
}
size_t adse_hot_bytes(const adse *db)   { return hi_dram_bytes(db->hi); }
size_t adse_page_bytes(const adse *db)  { return ns_resident_bytes(dt_store(db->dt)); }
size_t adse_hot_count(const adse *db)   { return hi_count(db->hi); }
size_t adse_size(const adse *db)        { return dt_size(db->dt); }
nstore *adse_store(adse *db)            { return dt_store(db->dt); }
uint64_t adse_wal_bytes(const adse *db)   { return db->w ? wal_bytes(db->w) : 0; }
uint64_t adse_wal_commits(const adse *db) { return db->w ? wal_commits(db->w) : 0; }
uint64_t adse_wal_sync_ns(const adse *db) { return db->w ? wal_sync_ns(db->w) : 0; }
const adse_stats *adse_get_stats(const adse *db) { return &db->st; }

void adse_reset_stats(adse *db) {
    double lam = db->st.lambda_cur;
    memset(&db->st, 0, sizeof db->st);
    db->st.lambda_cur = lam;
    ns_reset_stats(dt_store(db->dt));
    if (db->w) wal_reset_stats(db->w);
}

bool adse_validate(adse *db) {
    return dt_validate(db->dt) && hi_validate(db->hi) && cc_validate(db->cc);
}

uint64_t adse_shape_hash(adse *db) {
    adse_flush_hot(db);
    return dt_shape_hash(db->dt);
}

void adse_root_digest(adse *db, uint8_t out[32]) {
    adse_flush_hot(db);
    nstore *ns = dt_store(db->dt);
    const ns_stats *s0 = ns_get_stats(ns);
    uint64_t r0 = s0->digest_reads, w0 = s0->digest_writes;
    uint64_t sr0 = dt_side_reads(db->dt);
    bool was_dirty = db->dirty_since_root;
    db->dirty_since_root = false;
    dt_root_digest(db->dt, out);
    const ns_stats *s1 = ns_get_stats(ns);
    double dr = (double)(s1->digest_reads - r0);
    double dw = (double)(s1->digest_writes - w0);
    uint64_t dsr = dt_side_reads(db->dt) - sr0;
    /* When digests are currently pinned, use the exact delta of sidecar accesses
     * (side_reads in cbt.c) so hotspot only charges the few dirty sidecars it touches! */
    if (was_dirty && ns_digest_pin_all(ns) && dsr > 0 && dr == 0.0 && dw == 0.0) {
        dr = (double)dsr;
        dw = (double)dsr;
    }
    cc_on_digest_sweep(db->cc, dr, dw);
}

void adse_print_sim(const adse *db) { cc_print_sim(db->cc); }

const char *adse_policy_name(adse_policy p) {
    switch (p) {
    case POL_PAGE_ONLY:        return "page_only";
    case POL_RECORD_ONLY:      return "rec_only";
    case POL_FIXED_50_50:      return "fixed_50_50";
    case POL_DENSITY_KAPPA:    return "density_kappa";
    case POL_COST_MODEL:       return "cost_model";
    case POL_GHOST:            return "ghost";
    case POL_MINISIM:          return "minisim";
    case POL_MINISIM_3WAY:     return "minisim3";
    case POL_COST_MODEL_ADAPT: return "cost_adapt";
    default:                   return "unknown";
    }
}

const char *adse_dt_name(dt_kind k) {
    switch (k) {
    case DT_BTREE:  return "btree";
    case DT_CANON:  return "canon";
    case DT_PROLLY: return "prolly";
    case DT_SZX:    return "szx";
    default:        return "unknown";
    }
}
