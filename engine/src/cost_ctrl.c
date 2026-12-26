/*
 * cost_ctrl.c — Device-calibrated 3-state Lagrangian cost controller.
 * Implements Section 4 of the Q1 implementation plan.
 */
#include "cost_ctrl.h"
#include "minisim.h"
#include "ghost.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CC_VICTIMS      8
#define CC_PRICE_SAMPLE 16
#define CC_CTRL_WINDOW  1024u
#define CC_MAX_PENDING  64u
#define CC_MIN_PAGE_BUF (24u * 1024u) /* keep >= 6 pages for in-flight reads */

typedef struct {
    uint64_t key;
    nid_t    leaf_id;
    uint16_t len;
    uint8_t  lc;
    uint8_t  wr_ewma;
    uint8_t *val;
} pending_rec;

struct cost_ctrl {
    adse_config cfg;
    disk_tree  *dt;
    hot_index  *hi;
    freq_est   *fe;
    adse_stats *st;

    /* Shadow memory price lambda_t (us saved per op per byte) */
    double   lambda;
    double   prev_lr;          /* base 4 KB read latency at last lambda update (scale-invariance) */
    double   gamma_w;          /* empirical dirty-write coalescing factor [0, 1] */
    uint64_t hot_writes;
    uint64_t ctrl_ops;
    uint64_t rng;
    size_t   static_rec_cap;   /* cap for static policies (POL_FIXED_50_50 / KAPPA) */

    /* Re-entrancy-safe deferred queue for zero-I/O State 2 -> 1 extractions */
    pending_rec pending[CC_MAX_PENDING];
    uint32_t    pending_n;
    uint8_t    *pending_slab;
    uint8_t    *tmp_val;
    bool        in_drain;
    uint32_t    adm_margin;            /* counter steps a candidate must win by */
    minisim    *ms;                    /* POL_MINISIM only */
    ghost      *gh;                    /* POL_GHOST only (baseline) */
};

static inline uint64_t cc_mix(uint64_t z) {
    z += 0x9E3779B97F4A7C15ull;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
static inline uint64_t cc_rnd(cost_ctrl *cc) { return cc_mix(cc->rng++); }

/* ---------------- device I/O cost model ---------------- */

static void io_costs(const cost_ctrl *cc, uint32_t page_bytes, uint8_t wr_ewma,
                     double *l_read_out, double *l_eff_out) {
    double ar, br, aw, bw;
    ns_get_device_model(dt_store(cc->dt), &ar, &br, &aw, &bw);
    uint32_t aligned = ((page_bytes + 16u + NS_BLOCK - 1u) / NS_BLOCK) * NS_BLOCK;
    if (aligned < NS_BLOCK) aligned = NS_BLOCK;
    double lr = ar + (double)aligned / (br > 1.0 ? br : 1000.0);
    double lw = aw + (double)aligned / (bw > 1.0 ? bw : 1000.0);
    double rho_w = (double)wr_ewma / 255.0;
    double leff = lr + rho_w * cc->gamma_w * lw;
    if (l_read_out) *l_read_out = lr;
    if (l_eff_out)  *l_eff_out  = leff;
}

/* ---------------- intrusive per-leaf list maintenance ---------------- */

static void leaf_list_link(cost_ctrl *cc, nid_t leaf_id, hot_handle h, double rate) {
    leaf_meta *lm = fe_leaf(cc->fe, leaf_id);
    hot_hdr *hd = hi_hdr(cc->hi, h);
    hd->owner_leaf = leaf_id;
    hd->leaf_prev = 0;
    hd->leaf_next = lm->leaf_head;
    if (lm->leaf_head) hi_hdr(cc->hi, lm->leaf_head)->leaf_prev = h;
    lm->leaf_head = h;
    lm->hot_count++;
    (void)rate;
    if (lm->state == LEAF_COLD) lm->state = LEAF_RECORD;
}

static void leaf_list_unlink(cost_ctrl *cc, hot_handle h) {
    hot_hdr *hd = hi_hdr(cc->hi, h);
    nid_t leaf_id = hd->owner_leaf;
    leaf_meta *lm = fe_leaf(cc->fe, leaf_id);

    if (hd->leaf_prev) hi_hdr(cc->hi, hd->leaf_prev)->leaf_next = hd->leaf_next;
    else if (lm->leaf_head == h) lm->leaf_head = hd->leaf_next;
    if (hd->leaf_next) hi_hdr(cc->hi, hd->leaf_next)->leaf_prev = hd->leaf_prev;
    hd->leaf_prev = 0;
    hd->leaf_next = 0;

    if (lm->hot_count > 0) lm->hot_count--;
    if (lm->hot_count == 0 && lm->state == LEAF_RECORD) lm->state = LEAF_COLD;
}

/* Density gate: is this record at least kappa times hotter than its leaf's mean? */
static bool dense_enough(const cost_ctrl *cc, const leaf_meta *lm, double rec_rate, uint8_t leaf_c) {
    double kappa = cc->cfg.kappa > 0.0 ? cc->cfg.kappa : 8.0;
    return lm->leaf_recs <= 1 || rec_rate > kappa * fe_rate(cc->fe, leaf_c) / (double)lm->leaf_recs;
}

/* ---------------- DRAM accounting ---------------- */

size_t cc_dram_bytes(const cost_ctrl *cc) {
    return sizeof(cost_ctrl) + (size_t)CC_MAX_PENDING * cc->cfg.vsize + cc->cfg.vsize
         + minisim_dram_bytes(cc->ms) + ghost_dram_bytes(cc->gh);
}

static size_t fixed_overhead(const cost_ctrl *cc) {
    nstore *ns = dt_store(cc->dt);
    size_t dt_ovh = dt_dram_bytes(cc->dt) > ns_resident_bytes(ns)
                  ? (dt_dram_bytes(cc->dt) - ns_resident_bytes(ns)) : ns_overhead_bytes(ns);
    return dt_ovh + fe_dram_bytes(cc->fe) + cc_dram_bytes(cc) + 256u;
}

void cc_refresh_budget(cost_ctrl *cc) {
    size_t used_side = fixed_overhead(cc) + hi_dram_bytes(cc->hi);
    size_t page_budget = cc->cfg.budget > used_side ? (cc->cfg.budget - used_side) : 0;
    nstore *ns = dt_store(cc->dt);
    if (cc->cfg.digest_pin) {
        if (!ns_digest_pin_all(ns)) ns_set_digest_pin_all(ns, true);
        ns_set_digest_budget(ns, 0, false);
    } else if (cc->cfg.digest_split) {
        size_t fixed = fixed_overhead(cc) + ns_pinned_bytes(ns) + CC_MIN_PAGE_BUF;
        size_t avail = cc->cfg.budget > fixed ? (cc->cfg.budget - fixed) : 0;
        double ds = cc->cfg.digest_share;
        if (ds < 0.0) ds = 0.0;
        if (ds > 0.95) ds = 0.95;
        size_t d_bud = (size_t)((double)avail * ds);
        if (d_bud > page_budget) d_bud = page_budget;
        ns_set_digest_budget(ns, d_bud, true);
    } else {
        ns_set_digest_budget(ns, 0, false);
    }
    ns_set_budget(ns, page_budget);
    /* Update utilization percentages for telemetry */
    if (cc->cfg.budget > 0) {
        cc->st->rec_dram_pct    = 100.0 * (double)hi_dram_bytes(cc->hi) / (double)cc->cfg.budget;
        cc->st->page_dram_pct   = 100.0 * (double)ns_resident_bytes(ns) / (double)cc->cfg.budget;
        cc->st->digest_dram_pct = 100.0 * (double)ns_digest_resident_bytes(ns) / (double)cc->cfg.budget;
    }
}

/* Memory that pages and records compete for. */
static size_t cacheable_bytes(const cost_ctrl *cc) {
    size_t fixed = fixed_overhead(cc) + ns_pinned_bytes(dt_store(cc->dt)) + CC_MIN_PAGE_BUF;
    size_t avail = cc->cfg.budget > fixed + NS_BLOCK ? cc->cfg.budget - fixed : NS_BLOCK;
    if (cc->cfg.digest_split && !cc->cfg.digest_pin) {
        double ds = cc->cfg.digest_share;
        if (ds < 0.0) ds = 0.0;
        if (ds > 0.95) ds = 0.95;
        size_t d_bud = (size_t)((double)avail * ds);
        avail = avail > d_bud + NS_BLOCK ? (avail - d_bud) : NS_BLOCK;
    }
    return avail;
}

static size_t max_hot_bytes_allowed(const cost_ctrl *cc) {
    nstore *ns = dt_store(cc->dt);
    size_t fixed = fixed_overhead(cc) + ns_pinned_bytes(ns) + CC_MIN_PAGE_BUF;
    if (cc->cfg.budget <= fixed) return 0;
    size_t avail = cc->cfg.budget - fixed;
    if (cc->cfg.digest_split && !cc->cfg.digest_pin) {
        double ds = cc->cfg.digest_share;
        if (ds < 0.0) ds = 0.0;
        if (ds > 0.95) ds = 0.95;
        size_t d_bud = (size_t)((double)avail * ds);
        avail = avail > d_bud ? (avail - d_bud) : 0;
    }
    if (cc->cfg.policy == POL_PAGE_ONLY) return 0;
    if (cc->cfg.policy == POL_FIXED_50_50) {
        double s = (cc->cfg.hot_share > 0.0 && cc->cfg.hot_share <= 0.95) ? cc->cfg.hot_share : 0.50;
        return (size_t)((double)avail * s);
    }
    if (cc->cfg.policy == POL_DENSITY_KAPPA) {
        double s = cc->cfg.hot_share > 0.0 ? cc->cfg.hot_share : 0.75;
        return (size_t)((double)avail * s);
    }
    if (cc->cfg.policy == POL_RECORD_ONLY) return (size_t)((double)avail * 0.95);
    if (cc->cfg.policy == POL_GHOST) return (size_t)((double)avail * ghost_share(cc->gh));
    if (cc->cfg.policy == POL_MINISIM || cc->cfg.policy == POL_MINISIM_3WAY)
        return (size_t)((double)avail * minisim_current(cc->ms).share);
    /* POL_COST_MODEL / POL_COST_MODEL_ADAPT: dynamic 0..92% governed by lambda_t */
    return (size_t)((double)avail * 0.92);
}

/* ---------------- eviction & State 1 <-> 2 transitions ---------------- */

bool cc_evict_handle(cost_ctrl *cc, hot_handle h, bool writeback) {
    if (!h) return false;
    hot_hdr *hd = hi_hdr(cc->hi, h);
    if (!hd->in_use) return false;
    leaf_list_unlink(cc, h);
    hot_evicted ev = {0};
    bool ok = hi_erase_handle(cc->hi, h, &ev, cc->tmp_val);
    if (!ok) return false;
    if (writeback && ev.dirty) {
        dt_put(cc->dt, ev.key, cc->tmp_val, ev.len, NULL);
        cc->st->writebacks++;
    }
    uint8_t eff = fe_eff(cc->fe, ev.lc, ev.ep);
    fe_raise_cold(cc->fe, ev.key, eff);
    if (cc->gh) ghost_drop_rec(cc->gh, ev.key);
    cc->st->demotions++;
    return true;
}

bool cc_evict_key(cost_ctrl *cc, uint64_t key, bool writeback) {
    hot_handle h = hi_find_ro(cc->hi, key);
    return h ? cc_evict_handle(cc, h, writeback) : false;
}

static hot_handle pick_weakest_hot(cost_ctrl *cc, double *util_out, uint8_t *cnt_out) {
    hot_handle samp[CC_VICTIMS];
    size_t n = hi_sample(cc->hi, &cc->rng, samp, CC_VICTIMS);
    hot_handle best_h = 0;
    double best_u = 1e30;
    uint8_t best_c = 255;
    double m_rec = (double)hi_bytes_per_rec(cc->hi);

    for (size_t i = 0; i < n; i++) {
        hot_hdr *hd = hi_hdr(cc->hi, samp[i]);
        uint8_t c = fe_eff(cc->fe, hd->lc, hd->ep);
        const leaf_meta *lm = fe_leaf_ro(cc->fe, hd->owner_leaf);
        uint32_t pbytes = (lm && lm_bytes(lm)) ? lm_bytes(lm) : NS_BLOCK;
        double lr, leff;
        io_costs(cc, pbytes, hd->wr_ewma, &lr, &leff);
        double u = fe_key_rate(cc->fe, c) * leff / m_rec;
        if (u < best_u) {
            best_u = u;
            best_c = c;
            best_h = samp[i];
        }
    }
    if (util_out) *util_out = best_h ? best_u : 0.0;
    if (cnt_out)  *cnt_out  = best_h ? best_c : 0;
    return best_h;
}

/* Compute exact O(1) Delta_P(t) = B_page(P) - B_rec(P) from Section 4.3 */
static double compute_delta_page(const cost_ctrl *cc, const leaf_meta *lm,
                                 double *h_up_out, double *leff_out) {
    uint32_t mp = lm_bytes(lm) ? lm_bytes(lm) : (NS_BLOCK - 16u);
    double lr, leff;
    io_costs(cc, mp, lm->wr_ewma, &lr, &leff);
    double p_tot  = fe_rate(cc->fe, lm->c_tot);
    double p_scan = fe_rate(cc->fe, lm->c_scan);
    double p_hot  = 0.0;                  /* a leaf holds few hot records: walk them */
    for (hot_handle h = lm->leaf_head; h;) {
        const hot_hdr *hd = hi_hdr(cc->hi, h);
        p_hot += fe_key_rate(cc->fe, fe_eff(cc->fe, hd->lc, hd->ep));
        h = hd->leaf_next;
    }
    double p_cold = p_tot > p_hot ? (p_tot - p_hot) : 0.0;

    double lr_base, leff_base;
    io_costs(cc, NS_BLOCK, 0, &lr_base, &leff_base);
    double lam_eff = (cc->prev_lr > 1e-6) ? (cc->lambda * (lr_base / cc->prev_lr)) : cc->lambda;
    double extra_bytes = (double)mp - (double)lm->hot_count * (double)hi_bytes_per_rec(cc->hi);
    double delta = p_cold * leff + p_scan * lr - lam_eff * extra_bytes;

    /* Asymmetric upward hysteresis incorporating migration read + CPU detach cost */
    double horizon = (double)fe_epoch_len(cc->fe);
    if (horizon < 4096.0) horizon = 4096.0;
    double mig_cost = 0.5 * lr + 0.05 * (double)lm->hot_count;
    double h_up = mig_cost / horizon;
    if (h_up_out) *h_up_out = h_up;
    if (leff_out) *leff_out = leff;
    return delta;
}

/* State 1 -> State 2: Promote leaf P to page cache and detach all H_P from HotIndex
 * (strict zero double-caching!). */
static void promote_leaf_to_page(cost_ctrl *cc, nid_t leaf_id, uint64_t sample_key) {
    (void)sample_key;
    leaf_meta *lm0 = fe_leaf(cc->fe, leaf_id);
    if (lm0->state == LEAF_PAGE) return;

    /* Guard: do not promote to State 2 if page cache has no unpinned headroom */
    nstore *ns = dt_store(cc->dt);
    size_t mp = lm_bytes(lm0) ? lm_bytes(lm0) : NS_BLOCK;
    size_t used_side = fixed_overhead(cc) + hi_dram_bytes(cc->hi);
    size_t page_budget = cc->cfg.budget > used_side ? (cc->cfg.budget - used_side) : 0;
    size_t unpinned_cap = page_budget > ns_pinned_bytes(ns) ? (page_budget - ns_pinned_bytes(ns)) : 0;
    if (unpinned_cap < mp + 2u * NS_BLOCK) return;

    /* 1. Detach & flush all hot records belonging to this leaf.
     * Re-fetch fe_leaf() every iteration because dt_put() inside cc_evict_handle()
     * may grow fe->lm via realloc. */
    for (;;) {
        hot_handle h = fe_leaf(cc->fe, leaf_id)->leaf_head;
        if (!h) break;
        cc_evict_handle(cc, h, true);
    }
    /* 2. Mark page state = LEAF_PAGE and boost leaf GCLOCK weight in nstore (0 disk reads!) */
    leaf_meta *lm = fe_leaf(cc->fe, leaf_id);
    lm->state = LEAF_PAGE;
    lm->hot_count = 0;
    ns_set_clock_weight(ns, leaf_id, 6);
    if (cc->hi->vt->shrink_if_needed) cc->hi->vt->shrink_if_needed(cc->hi);
    cc_refresh_budget(cc);
    cc->st->state_1_to_2++;
}

/* Admit a record (key, val) into State 1 (HotIndex), respecting strict budget. */
static bool admit_record(cost_ctrl *cc, nid_t leaf_id, uint64_t key,
                         const void *val, uint16_t len, uint8_t c, uint8_t wr_ewma,
                         bool check_cost) {
    if (cc->cfg.policy == POL_PAGE_ONLY) return false;
    if (hi_find_ro(cc->hi, key)) return false;

    leaf_meta *lm = fe_leaf(cc->fe, leaf_id);
    /* Zero double-caching guard: never admit into HotIndex if leaf is in State 2 */
    if (lm->state == LEAF_PAGE) return false;

    double m_rec = (double)hi_bytes_per_rec(cc->hi);
    uint32_t mp = lm_bytes(lm) ? lm_bytes(lm) : (NS_BLOCK - 16u);
    double lr, leff;
    io_costs(cc, mp, wr_ewma, &lr, &leff);
    double cand_rate = fe_key_rate(cc->fe, c);
    double cand_util = cand_rate * leff / m_rec;

    size_t max_hb = max_hot_bytes_allowed(cc);
    if (max_hb < (size_t)m_rec) return false;

    bool is_cost_pol = (cc->cfg.policy == POL_COST_MODEL || cc->cfg.policy == POL_COST_MODEL_ADAPT);
    if (check_cost && is_cost_pol) {
        /* Must beat shadow memory price lambda_t with 15% admission hysteresis */
        double lr_base, leff_base;
        io_costs(cc, NS_BLOCK, 0, &lr_base, &leff_base);
        double lam_eff = (cc->prev_lr > 1e-6) ? (cc->lambda * (lr_base / cc->prev_lr)) : cc->lambda;
        if (cand_util <= lam_eff * 1.15) {
            cc->st->cost_rejects++;
            return false;
        }
    }

    size_t cur_hb = hi_dram_bytes(cc->hi);
    if (cur_hb + (size_t)m_rec > max_hb) {
        /* HotIndex at cap: compare against weakest sampled hot victim */
        double vic_u = 0.0; uint8_t vic_c = 0;
        hot_handle vh = pick_weakest_hot(cc, &vic_u, &vic_c);
        if (!vh) return false;
        bool beats = is_cost_pol ? (cand_util > vic_u * 1.10) : (c > vic_c + cc->adm_margin);
        if (!beats) {
            cc->st->admission_rejects++;
            if (cc->gh) ghost_drop_rec(cc->gh, key);
            return false;
        }
        /* Copy val safely because val may point into a leaf buffer that eviction could touch */
        uint8_t local_v[1024];
        void *vcopy = len <= sizeof(local_v) ? (void *)local_v : malloc(len);
        memcpy(vcopy, val, len);
        cc_evict_handle(cc, vh, true);
        val = vcopy;
        hot_handle nh = hi_insert(cc->hi, key, val, len, leaf_id, c, fe_epoch(cc->fe), wr_ewma, false);
        if (vcopy != (void *)local_v) free(vcopy);
        if (!nh) return false;
        leaf_list_link(cc, leaf_id, nh, cand_rate);
        cc->st->promotions++;
        cc->st->state_0_to_1++;
        return true;
    }

    /* Check total DRAM budget (may need to nudge page cache or evict a weak hot record) */
    nstore *ns = dt_store(cc->dt);
    size_t total_now = fixed_overhead(cc) + cur_hb + ns_pinned_bytes(ns) + CC_MIN_PAGE_BUF;
    if (total_now + (size_t)m_rec > cc->cfg.budget) return false;

    hot_handle nh = hi_insert(cc->hi, key, val, len, leaf_id, c, fe_epoch(cc->fe), wr_ewma, false);
    if (!nh) return false;
    leaf_list_link(cc, leaf_id, nh, cand_rate);
    cc->st->promotions++;
    cc->st->state_0_to_1++;
    if ((hi_count(cc->hi) & 63u) == 0) cc_refresh_budget(cc);
    return true;
}

/* ---------------- zero-I/O eviction hook (State 2 -> 1) ---------------- */

typedef struct {
    cost_ctrl *cc;
    nid_t      leaf_id;
    double     leff;
    double     m_rec;
    double     thresh;
    double     avg_leaf_rate;
    uint8_t    wr_ewma;
} evict_scan_ctx;

static bool on_evicted_rec(void *c, uint64_t key, const void *val, uint32_t len) {
    evict_scan_ctx *ec = (evict_scan_ctx *)c;
    cost_ctrl *cc = ec->cc;
    if (cc->pending_n >= CC_MAX_PENDING) return false;
    uint8_t cnt = fe_est_cold(cc->fe, key);
    if (cnt < 2) return true;
    double rr = fe_key_rate(cc->fe, cnt);
    /* Asymmetric downward hysteresis: extract only genuine hot outliers from evicted pages,
     * never densely clustered hotspot pages (prevents 1<->2 ping-pong). */
    if (ec->avg_leaf_rate > 0.0 && rr <= 2.5 * ec->avg_leaf_rate) return true;
    double u = rr * ec->leff / ec->m_rec;
    if (u <= ec->thresh) return true;
    if (len > cc->cfg.vsize) len = cc->cfg.vsize;
    pending_rec *pr = &cc->pending[cc->pending_n++];
    pr->key = key;
    pr->leaf_id = ec->leaf_id;
    pr->len = (uint16_t)len;
    pr->lc = cnt;
    pr->wr_ewma = ec->wr_ewma;
    memcpy(pr->val, val, len);
    return true;
}

void cc_on_page_evict_hook(void *ctx, nid_t id, const void *buf, uint32_t bytes) {
    cost_ctrl *cc = (cost_ctrl *)ctx;
    if (cc->gh) { ghost_drop_page(cc->gh, id); return; }
    if (cc->in_drain || cc->cfg.policy == POL_PAGE_ONLY) return;
    bool is_cost_pol = (cc->cfg.policy == POL_COST_MODEL || cc->cfg.policy == POL_COST_MODEL_ADAPT);
    leaf_meta *lm = (id < fe_leaf_slots(cc->fe)) ? fe_leaf(cc->fe, id) : NULL;
    if (lm && lm->state == LEAF_PAGE) lm->state = LEAF_COLD;
    if (!is_cost_pol || !lm) return;

    double lr, leff, lr_base, leff_base;
    io_costs(cc, bytes ? bytes : NS_BLOCK, lm->wr_ewma, &lr, &leff);
    io_costs(cc, NS_BLOCK, 0, &lr_base, &leff_base);
    double lam_eff = (cc->prev_lr > 1e-6) ? (cc->lambda * (lr_base / cc->prev_lr)) : cc->lambda;
    double avg_lr = fe_rate(cc->fe, lm->c_tot) / (double)(lm->leaf_recs > 0 ? lm->leaf_recs : 1);
    evict_scan_ctx ec = {
        cc, id, leff, (double)hi_bytes_per_rec(cc->hi),
        lam_eff * 1.50, avg_lr, lm->wr_ewma
    };
    /* Zero disk I/O, zero nstore re-entrancy: scans the in-RAM buffer right before free() */
    dt_iter_leaf_buf(cc->dt, buf, on_evicted_rec, &ec);
}

void cc_drain_pending(cost_ctrl *cc) {
    if (!cc->pending_n || cc->in_drain) return;
    cc->in_drain = true;
    uint32_t n = cc->pending_n;
    cc->pending_n = 0;
    bool any = false;
    for (uint32_t i = 0; i < n; i++) {
        pending_rec *pr = &cc->pending[i];
        if (admit_record(cc, pr->leaf_id, pr->key, pr->val, pr->len, pr->lc, pr->wr_ewma, true)) {
            cc->st->zero_io_extractions++;
            any = true;
        }
    }
    if (any) {
        cc->st->state_2_to_1++;
        cc_refresh_budget(cc);
    }
    cc->in_drain = false;
}

/* ---------------- public hot / cold / scan callbacks ---------------- */

void cc_on_hot_hit(cost_ctrl *cc, hot_handle h, bool is_write) {
    hot_hdr *hd = hi_hdr(cc->hi, h);
    uint8_t old_c = fe_eff(cc->fe, hd->lc, hd->ep);
    double old_r = fe_key_rate(cc->fe, old_c);
    uint8_t new_c = fe_touch_hot(cc->fe, &hd->lc, &hd->ep);
    double new_r = fe_key_rate(cc->fe, new_c);

    if (is_write) {
        cc->hot_writes++;
        hd->wr_ewma = (uint8_t)((hd->wr_ewma * 7u + 255u + 4u) >> 3);
    } else {
        hd->wr_ewma = (uint8_t)((hd->wr_ewma * 7u + 4u) >> 3);
    }

    /* Update owning leaf's total heat on EVERY hot hit to prevent promotion cascades! */
    fe_touch_leaf(cc->fe, hd->owner_leaf, is_write, false);
    leaf_meta *lm = fe_leaf(cc->fe, hd->owner_leaf);
    if (new_r != old_r && cc->hi->vt->notify_heat) cc->hi->vt->notify_heat(cc->hi, h, old_r, new_r);
    if (cc->ms && minisim_sampled(cc->ms, hd->owner_leaf))
        minisim_access(cc->ms, hd->owner_leaf, lm_bytes(lm), hd->key, new_c, fe_epoch(cc->fe),
                       dense_enough(cc, lm, new_r, lm->c_tot), is_write, false);
}

void cc_on_cold_access(cost_ctrl *cc, const dt_leaf_info *info, uint64_t key,
                       const void *val, uint32_t len, bool is_write) {
    if (!info || !info->leaf_id) return;
    nid_t leaf_id = info->leaf_id;
    leaf_meta *lm = fe_leaf(cc->fe, leaf_id);
    lm->leaf_recs  = (uint16_t)(info->leaf_recs > 0 ? info->leaf_recs : 1);
    lm->leaf_b16 = (uint16_t)(((info->leaf_bytes ? info->leaf_bytes : NS_BLOCK - 16u) + 15u) >> 4);

    uint8_t cl = fe_touch_leaf(cc->fe, leaf_id, is_write, false);
    if (cc->cfg.policy == POL_PAGE_ONLY) return;

    bool passed_dk = false;
    uint8_t c = fe_touch_cold(cc->fe, key, &passed_dk);
    if (cc->ms) {
        bool dense = dense_enough(cc, lm, fe_key_rate(cc->fe, c), cl);
        if (minisim_sampled(cc->ms, leaf_id))
            minisim_access(cc->ms, leaf_id, lm_bytes(lm), key, passed_dk ? c : 0,
                           fe_epoch(cc->fe), dense, is_write, false);
        ms_policy mp = minisim_current(cc->ms);
        if (!passed_dk || c < 2 || mp.share <= 0.0) return;
        if (mp.gate && !dense) { cc->st->density_rejects++; return; }
        admit_record(cc, leaf_id, key, val, (uint16_t)len, c, lm->wr_ewma, false);
        return;
    }
    if (cc->gh) {
        if (!info->was_cached)
            ghost_miss(cc->gh, key, leaf_id, hi_dram_bytes(cc->hi),
                       ns_resident_bytes(dt_store(cc->dt)) - ns_pinned_bytes(dt_store(cc->dt)));
        if (passed_dk && c >= 2)
            admit_record(cc, leaf_id, key, val, (uint16_t)len, c, lm->wr_ewma, false);
        return;
    }
    if (!passed_dk || c < 2) return;

    /* Policy dispatch */
    if (cc->cfg.policy == POL_DENSITY_KAPPA) {
        if (!dense_enough(cc, lm, fe_key_rate(cc->fe, c), cl)) {
            cc->st->density_rejects++;
            return;
        }
        admit_record(cc, leaf_id, key, val, (uint16_t)len, c, lm->wr_ewma, false);
        return;
    }

    if (cc->cfg.policy == POL_RECORD_ONLY || cc->cfg.policy == POL_FIXED_50_50) {
        admit_record(cc, leaf_id, key, val, (uint16_t)len, c, lm->wr_ewma, false);
        return;
    }

    /* POL_COST_MODEL / POL_COST_MODEL_ADAPT */
    double h_up = 0.0, leff = 0.0;
    uint8_t wr_ewma = lm->wr_ewma;
    uint8_t cur_state = lm->state;
    double delta = compute_delta_page(cc, lm, &h_up, &leff);
    if (delta > h_up) {
        /* Whole-page caching dominates record caching for this leaf! */
        if (cur_state != LEAF_PAGE) {
            promote_leaf_to_page(cc, leaf_id, key);
        } else {
            ns_set_clock_weight(dt_store(cc->dt), leaf_id, 6);
        }
        return;
    }

    if (cur_state == LEAF_PAGE) {
        /* Page is in State 2 and still resident: check downward hysteresis */
        if (delta < -h_up && !ns_is_cached(dt_store(cc->dt), leaf_id)) {
            fe_leaf(cc->fe, leaf_id)->state = LEAF_COLD;
        } else {
            return; /* zero double-caching */
        }
    }

    admit_record(cc, leaf_id, key, val, (uint16_t)len, c, wr_ewma, true);
}

void cc_on_scan_leaf(cost_ctrl *cc, nid_t leaf_id) {
    if (!leaf_id) return;
    fe_touch_leaf(cc->fe, leaf_id, false, true);
    if (cc->ms && minisim_sampled(cc->ms, leaf_id))
        minisim_access(cc->ms, leaf_id, lm_bytes(fe_leaf(cc->fe, leaf_id)), 0, 0,
                       fe_epoch(cc->fe), false, false, true);
}

/* ---------------- primal-dual shadow price lambda_t update ---------------- */

static int cmp_dbl(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y;
}

static void update_shadow_price(cost_ctrl *cc) {
    bool is_cost_pol = (cc->cfg.policy == POL_COST_MODEL || cc->cfg.policy == POL_COST_MODEL_ADAPT);
    if (!is_cost_pol) {
        cc_refresh_budget(cc);
        return;
    }

    /* Update empirical dirty-write coalescing efficiency gamma_w */
    if (cc->hot_writes > 64) {
        double ratio = (double)cc->st->writebacks / (double)cc->hot_writes;
        double g = 1.0 - (ratio > 1.0 ? 1.0 : ratio);
        cc->gamma_w = 0.9 * cc->gamma_w + 0.1 * g;
    }

    double utils[2 * CC_PRICE_SAMPLE];
    int nu = 0;
    double m_rec = (double)hi_bytes_per_rec(cc->hi);

    /* Sample marginal utilities of resident records */
    hot_handle hs[CC_PRICE_SAMPLE];
    size_t nh = hi_sample(cc->hi, &cc->rng, hs, CC_PRICE_SAMPLE);
    for (size_t i = 0; i < nh; i++) {
        hot_hdr *hd = hi_hdr(cc->hi, hs[i]);
        uint8_t c = fe_eff(cc->fe, hd->lc, hd->ep);
        const leaf_meta *lm = fe_leaf_ro(cc->fe, hd->owner_leaf);
        uint32_t pb = (lm && lm_bytes(lm)) ? lm_bytes(lm) : NS_BLOCK;
        double lr, leff;
        io_costs(cc, pb, hd->wr_ewma, &lr, &leff);
        utils[nu++] = fe_key_rate(cc->fe, c) * leff / m_rec;
    }

    /* Sample marginal utilities of unpinned cached pages */
    nstore *ns = dt_store(cc->dt);
    size_t n_cached = ns_cached_count(ns);
    for (int i = 0; i < CC_PRICE_SAMPLE && n_cached > 0; i++) {
        uint32_t pb = 0; unsigned rw = 0;
        nid_t pid = ns_sample_cached_ex(ns, cc_rnd(cc), &pb, &rw);
        if (!pid || !pb) continue;
        const leaf_meta *lm = fe_leaf_ro(cc->fe, pid);
        if (!lm) { utils[nu++] = 0.0; continue; }
        double lr, leff;
        io_costs(cc, pb, lm->wr_ewma, &lr, &leff);
        double u = (fe_rate(cc->fe, lm->c_tot) * leff + fe_rate(cc->fe, lm->c_scan) * lr) / (double)pb;
        utils[nu++] = u;
    }

    double lr_base, leff_base;
    io_costs(cc, NS_BLOCK, 0, &lr_base, &leff_base);
    if (cc->prev_lr > 1e-6) cc->lambda *= (lr_base / cc->prev_lr);
    cc->prev_lr = lr_base;

    size_t total_used = fixed_overhead(cc) + hi_dram_bytes(cc->hi) + ns_resident_bytes(ns);
    double pressure = cc->cfg.budget > 0 ? (double)total_used / (double)cc->cfg.budget : 1.0;

    if (nu >= 4) {
        qsort(utils, (size_t)nu, sizeof(double), cmp_dbl);
        /* 25th percentile = market-clearing marginal utility of resident items */
        double q25 = utils[nu / 4];
        /* Primal-dual pressure scaling around target 95% utilization */
        double mult = exp(1.5 * (pressure - 0.95));
        double target = q25 * mult;
        /* Floor so uniform noise never floods record tier: require >= 4 accesses/epoch */
        double min_lam = fe_rate(cc->fe, 4) * lr_base / m_rec;
        if (target < min_lam) target = min_lam;
        cc->lambda = 0.80 * cc->lambda + 0.20 * target;
    } else if (pressure < 0.80) {
        cc->lambda *= 0.85;
    }
    if (cc->lambda < 1e-12) cc->lambda = 1e-12;
    if (cc->lambda > 1e3)   cc->lambda = 1e3;

    /* Proactively demote hot records that have fallen well below lambda_t (returns DRAM to pages!) */
    for (int v = 0; v < 16 && hi_count(cc->hi) > 0; v++) {
        double vu = 0.0; uint8_t vc = 0;
        hot_handle vh = pick_weakest_hot(cc, &vu, &vc);
        if (!vh || vu >= cc->lambda * 0.70) break;
        cc_evict_handle(cc, vh, true);
    }
    if (cc->hi->vt->shrink_if_needed) cc->hi->vt->shrink_if_needed(cc->hi);
    cc_refresh_budget(cc);

    cc->st->lambda_cur = cc->lambda;
    cc->st->epoch_len_cur = fe_epoch_len(cc->fe);
    cc->st->decay_switches = fe_decay_switches(cc->fe);
}

static void on_moved(void *ctx, uint32_t leaf, hot_handle now) {
    fe_leaf(((cost_ctrl *)ctx)->fe, leaf)->leaf_head = now;
}

void cc_tick(cost_ctrl *cc, uint64_t key, bool is_hot_hit) {
    fe_tick(cc->fe, key, is_hot_hit);
    if (++cc->ctrl_ops >= CC_CTRL_WINDOW) {
        cc->ctrl_ops = 0;
        update_shadow_price(cc);
        if (cc->ms) {
            size_t now = cacheable_bytes(cc), was = minisim_cacheable(cc->ms);
            if (minisim_is_3way(cc->ms)) {
                nstore *ns = dt_store(cc->dt);
                size_t dpin = ns_digest_total_bytes(ns), wdpin = minisim_d_pin_bytes(cc->ms);
                /* For 3-way, compare total budget available before digest pinning */
                size_t raw_avail = now + (minisim_current(cc->ms).dig_pin ? dpin : 0);
                if (raw_avail + raw_avail / 8u < was || was + was / 8u < raw_avail) {
                    cc->ms = minisim_resize_3way(cc->ms, raw_avail, dpin,
                                                 (size_t)hi_bytes_per_rec(cc->hi), cc->cfg.budget / 50);
                    cc_refresh_budget(cc);
                } else if (dpin > wdpin) {
                    minisim_update_d_pin(cc->ms, dpin);
                }
                if (minisim_decide(cc->ms)) {
                    ns_set_digest_pin_all(ns, minisim_current(cc->ms).dig_pin);
                    cc_refresh_budget(cc);
                }
            } else {
                if (now + now / 16u < was || was + was / 16u < now) {
                    cc->ms = minisim_resize(cc->ms, now, (size_t)hi_bytes_per_rec(cc->hi), cc->cfg.budget / 50);
                    cc_refresh_budget(cc);
                }
                minisim_decide(cc->ms);
            }
        }
    }
    /* Hard DRAM budget guard for ALL policies (prevents overshoot when inserts
     * grow nstore's mapping table or pinned inner nodes, e.g., on YCSB-D). */
    size_t hard_side = fixed_overhead(cc) + hi_dram_bytes(cc->hi)
                     + ns_pinned_bytes(dt_store(cc->dt)) + CC_MIN_PAGE_BUF;
    if (hard_side > cc->cfg.budget) {
        for (int i = 0; i < 64 && hi_count(cc->hi); i++) {
            hot_handle v = pick_weakest_hot(cc, NULL, NULL);
            if (!v || !cc_evict_handle(cc, v, true)) break;
        }
        hot_hash_compact(cc->hi, on_moved, cc);
        if (cc->hi->vt->shrink_if_needed) cc->hi->vt->shrink_if_needed(cc->hi);
        cc_refresh_budget(cc);
    } else if ((cc->ms || cc->gh) && hi_dram_bytes(cc->hi) > max_hot_bytes_allowed(cc) + 192u * hi_bytes_per_rec(cc->hi)) {
        /* After the split moves toward pages, hand memory back a few records at a time. */
        for (int i = 0; i < 4 && hi_count(cc->hi); i++) {
            hot_handle v = pick_weakest_hot(cc, NULL, NULL);
            if (!v || !cc_evict_handle(cc, v, true)) break;
        }
        if ((cc->ctrl_ops & 63u) == 0) {
            hot_hash_compact(cc->hi, on_moved, cc);
            if (cc->hi->vt->shrink_if_needed) cc->hi->vt->shrink_if_needed(cc->hi);
            cc_refresh_budget(cc);
        }
    }
}

/* ---------------- flush dirty records ---------------- */

typedef struct { uint64_t key; hot_handle h; } flush_pair;
static int cmp_fp(const void *a, const void *b) {
    uint64_t x = ((const flush_pair *)a)->key, y = ((const flush_pair *)b)->key;
    return x < y ? -1 : x > y;
}
typedef struct { flush_pair *arr; size_t n, cap; } flush_vec;
static bool collect_dirty(void *c, hot_handle h, const hot_hdr *hd, const void *v) {
    (void)v;
    if (!hd->dirty) return true;
    flush_vec *fv = (flush_vec *)c;
    if (fv->n == fv->cap) {
        fv->cap = fv->cap ? fv->cap * 2u : 64u;
        fv->arr = (flush_pair *)realloc(fv->arr, fv->cap * sizeof *fv->arr);
        if (!fv->arr) abort();
    }
    fv->arr[fv->n++] = (flush_pair){hd->key, h};
    return true;
}

void cc_flush_dirty(cost_ctrl *cc) {
    if (!hi_count(cc->hi)) return;
    flush_vec fv = {0};
    hi_iter_range(cc->hi, 0, UINT64_MAX, collect_dirty, &fv);
    if (fv.n > 1) qsort(fv.arr, fv.n, sizeof *fv.arr, cmp_fp);
    for (size_t i = 0; i < fv.n; i++) {
        hot_handle h = fv.arr[i].h;
        hot_hdr *hd = hi_hdr(cc->hi, h);
        if (hd->in_use && hd->dirty) {
            hd->dirty = 0;
            if (cc->hi->vt->notify_heat) cc->hi->vt->notify_heat(cc->hi, h, -1.0, -1.0);
            dt_put(cc->dt, hd->key, hi_val(cc->hi, h), hd->len, NULL);
            cc->st->writebacks++;
        }
    }
    free(fv.arr);
}

/* ---------------- lifecycle & validation ---------------- */

cost_ctrl *cc_create(const adse_config *cfg, disk_tree *dt, hot_index *hi, freq_est *fe,
                     adse_stats *stats) {
    cost_ctrl *cc = (cost_ctrl *)calloc(1, sizeof *cc);
    if (!cc) abort();
    cc->cfg = *cfg;
    bool is_cost = cfg->policy == POL_COST_MODEL || cfg->policy == POL_COST_MODEL_ADAPT;
    cc->dt = dt;
    cc->hi = hi;
    cc->fe = fe;
    cc->st = stats;
    cc->rng = cfg->seed ? cfg->seed ^ 0xC057C751ull : 0xC057C751ull;
    cc->gamma_w = 0.85;
    cc->tmp_val = (uint8_t *)calloc(1, cfg->vsize ? cfg->vsize : 1);
    cc->pending_slab = (uint8_t *)calloc(CC_MAX_PENDING, cfg->vsize ? cfg->vsize : 1);
    if (!cc->tmp_val || !cc->pending_slab) abort();
    for (uint32_t i = 0; i < CC_MAX_PENDING; i++)
        cc->pending[i].val = cc->pending_slab + (size_t)i * (cfg->vsize ? cfg->vsize : 1);

    /* Initial shadow price lambda_0: ~2 accesses per epoch per record byte */
    double lr, leff;
    io_costs(cc, NS_BLOCK, 0, &lr, &leff);
    double m_rec = (double)hi_bytes_per_rec(hi);
    cc->prev_lr = lr;
    cc->lambda = (2.0 / (double)(fe_epoch_len(fe) * 2u)) * lr / (m_rec > 1.0 ? m_rec : 128.0);
    cc->st->lambda_cur = cc->lambda;

    ns_set_evict_hook(dt_store(dt), cc_on_page_evict_hook, cc);
    cc->adm_margin = is_cost ? 2u : 0u;
    fe_set_saturating(fe, !is_cost);
    if (cfg->policy == POL_GHOST) cc->gh = ghost_create(cacheable_bytes(cc), (size_t)hi_bytes_per_rec(hi),
                                                         cfg->ackey_rule);
    if (cfg->policy == POL_MINISIM || cfg->policy == POL_MINISIM_3WAY) {
        nstore *ns = dt_store(dt);
        size_t avail = cacheable_bytes(cc);
        /* Device costs are read once here: decisions never depend on live timings. */
        double ar, br, aw, bw;
        ns_get_device_model(ns, &ar, &br, &aw, &bw);
        if (cfg->policy == POL_MINISIM_3WAY)
            cc->ms = minisim_create_3way(avail, ns_digest_total_bytes(ns),
                                         (size_t)hi_bytes_per_rec(hi), cfg->budget / 50,
                                         ar + NS_BLOCK / br, aw + NS_BLOCK / bw, cc->rng);
        else
            cc->ms = minisim_create(avail, (size_t)hi_bytes_per_rec(hi), cfg->budget / 50,
                                    ar + NS_BLOCK / br, aw + NS_BLOCK / bw, cc->rng);
    }
    cc_refresh_budget(cc);
    return cc;
}

void cc_destroy(cost_ctrl *cc) {
    if (!cc) return;
    if (cc->dt && dt_store(cc->dt)) ns_set_evict_hook(dt_store(cc->dt), NULL, NULL);
    minisim_destroy(cc->ms);
    ghost_destroy(cc->gh);
    free(cc->tmp_val);
    free(cc->pending_slab);
    free(cc);
}

void cc_on_digest_sweep(cost_ctrl *cc, double d_reads, double d_writes) {
    if (!cc || !cc->ms || !minisim_is_3way(cc->ms)) return;
    minisim_digest_sweep(cc->ms, d_reads, d_writes);
}

void cc_print_sim(const cost_ctrl *cc) {
    if (!cc->ms) return;
    printf("    sim 1/%u, %llu switches:", 1u << minisim_shift(cc->ms), (unsigned long long)minisim_switches(cc->ms));
    unsigned np = minisim_npol(cc->ms);
    for (unsigned p = 0; p < np; p++) {
        ms_policy q; double c = minisim_cost(cc->ms, p, &q);
        printf(" %s%.2f%s=%.2f", q.dig_pin ? "pin+" : "", q.share, q.gate ? "g" : "", c);
    }
    printf("\n");
}

bool cc_validate(const cost_ctrl *cc) {
    size_t n_leaves = fe_leaf_slots(cc->fe);
    size_t total_linked = 0;
    for (size_t lid = 0; lid < n_leaves; lid++) {
        const leaf_meta *lm = fe_leaf_ro(cc->fe, (nid_t)lid);
        if (!lm) continue;
        /* Invariant: State 2 (LEAF_PAGE) must have ZERO records in HotIndex */
        if (lm->state == LEAF_PAGE && (lm->hot_count != 0 || lm->leaf_head != 0)) {
            ((cost_ctrl *)cc)->st->double_cache_violations++;
            return false;
        }
        size_t cnt = 0;
        hot_handle prev = 0, cur = lm->leaf_head;
        while (cur) {
            const hot_hdr *hd = hi_hdr(cc->hi, cur);
            if (!hd->in_use || hd->owner_leaf != (nid_t)lid || hd->leaf_prev != prev) return false;
            prev = cur;
            cur = hd->leaf_next;
            cnt++;
            if (cnt > hi_count(cc->hi) + 1) return false; /* cycle guard */
        }
        if (cnt != lm->hot_count) return false;
        total_linked += cnt;
    }
    return total_linked == hi_count(cc->hi);
}
