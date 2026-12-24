/*
 * hot_zz.c — 2-Rank Zip-Zip Tree HotIndex backends (HOT_ZZ_STATIC & HOT_ZZ_ADAPTIVE)
 *            wrapping the Phase-0 sampling-fixed compact 32B zz_fast engine over hot_slab.
 */
#include "hot_slab.h"
#include "zz_fast.h"
#include <stdlib.h>
#include <string.h>

typedef struct {
    hot_slab slab;
    zzf_tree tree;
    bool     adaptive;
} hzz_impl;

static hot_handle hzz_find(hot_index *hi, uint64_t key) {
    hzz_impl *m = (hzz_impl *)hi->impl;
    uint64_t h = 0;
    return zzf_find(&m->tree, key, &h) ? (hot_handle)h : 0;
}

static hot_handle hzz_find_ro(const hot_index *hi, uint64_t key) {
    const hzz_impl *m = (const hzz_impl *)hi->impl;
    uint64_t h = 0;
    return zzf_find_ro(&m->tree, key, &h) ? (hot_handle)h : 0;
}

static hot_hdr *hzz_hdr(const hot_index *hi, hot_handle h) { return hs_hdr(&((const hzz_impl *)hi->impl)->slab, h); }
static uint8_t *hzz_val(const hot_index *hi, hot_handle h) { return hs_val(&((const hzz_impl *)hi->impl)->slab, h); }

static hot_handle hzz_insert(hot_index *hi, uint64_t key, const void *val, uint16_t len,
                             nid_t leaf, uint8_t lc, uint16_t ep, uint8_t wr, bool dirty) {
    hzz_impl *m = (hzz_impl *)hi->impl;
    uint64_t ex = 0;
    if (zzf_find_ro(&m->tree, key, &ex)) {
        hot_handle h = (hot_handle)ex;
        hot_hdr *hd = hs_hdr(&m->slab, h);
        hd->len = len; hd->lc = lc; hd->ep = ep; hd->wr_ewma = wr; hd->dirty = dirty ? 1 : 0;
        if (val && len) memcpy(hs_val(&m->slab, h), val, len);
        return h;
    }
    hot_handle h = hs_alloc(&m->slab, key, val, len, leaf, lc, ep, wr, dirty);
    zzf_insert(&m->tree, key, (uint64_t)h, 1.0);
    return h;
}

static bool hzz_erase_handle(hot_index *hi, hot_handle h, hot_evicted *ev, void *val_out) {
    hzz_impl *m = (hzz_impl *)hi->impl;
    if (!h) return false;
    hot_hdr *hd = hs_hdr(&m->slab, h);
    if (!hd->in_use) return false;
    zzf_delete(&m->tree, hd->key, NULL);
    hs_free(&m->slab, h, ev, val_out);
    return true;
}

static bool hzz_erase(hot_index *hi, uint64_t key, hot_evicted *ev, void *val_out) {
    hot_handle h = hzz_find_ro(hi, key);
    return h ? hzz_erase_handle(hi, h, ev, val_out) : false;
}

static size_t hzz_sample(const hot_index *hi, uint64_t *rng, hot_handle *out, size_t k) {
    return hs_sample(&((const hzz_impl *)hi->impl)->slab, rng, out, k);
}

static bool hzz_iter_rec(const hzz_impl *m, uint32_t cur, uint64_t lo, uint64_t hi_k,
                         hot_iter_fn fn, void *ctx, size_t *em) {
    if (!cur) return true;
    const zzf_node *x = &m->tree.pool[cur];
    if (x->key > lo && !hzz_iter_rec(m, x->left, lo, hi_k, fn, ctx, em)) return false;
    if (x->key >= lo && x->key <= hi_k) {
        hot_handle h = (hot_handle)x->val;
        (*em)++;
        if (!fn(ctx, h, hs_hdr(&m->slab, h), hs_val(&m->slab, h))) return false;
    }
    if (x->key < hi_k && !hzz_iter_rec(m, x->right, lo, hi_k, fn, ctx, em)) return false;
    return true;
}

static size_t hzz_iter_range(const hot_index *hi, uint64_t lo, uint64_t hi_k,
                             hot_iter_fn fn, void *ctx) {
    const hzz_impl *m = (const hzz_impl *)hi->impl;
    size_t em = 0;
    hzz_iter_rec(m, m->tree.root, lo, hi_k, fn, ctx, &em);
    return em;
}

static bool hzz_range_summary(const hot_index *hi, uint64_t lo, uint64_t hi_k, hot_range_agg *out) {
    (void)hi;(void)lo;(void)hi_k;(void)out; return false;
}
static void hzz_notify_heat(hot_index *hi, hot_handle h, double o, double n) { (void)hi;(void)h;(void)o;(void)n; }

static void hzz_shrink(hot_index *hi) {
    hzz_impl *m = (hzz_impl *)hi->impl;
    if (m->slab.used == 0 && m->tree.cap > 1024u) {
        zzf_mode_t mode = m->tree.mode;
        uint64_t rng = m->tree.rng;
        double hl = (double)m->tree.epoch_len;
        zzf_destroy(&m->tree);
        zzf_init(&m->tree, mode, 512u, rng, hl);
    }
    hs_shrink(&m->slab);
}

static size_t hzz_count(const hot_index *hi) { return ((const hzz_impl *)hi->impl)->slab.used; }
static size_t hzz_dram(const hot_index *hi) {
    const hzz_impl *m = (const hzz_impl *)hi->impl;
    return sizeof(hot_index) + sizeof(hzz_impl) + m->slab.dram + (size_t)m->tree.cap * sizeof(zzf_node);
}
static size_t hzz_bpr(const hot_index *hi) {
    return (size_t)((const hzz_impl *)hi->impl)->slab.stride + sizeof(zzf_node) + 8u;
}
static bool hzz_validate(const hot_index *hi) {
    const hzz_impl *m = (const hzz_impl *)hi->impl;
    return zzf_validate(&m->tree) && m->tree.size == m->slab.used;
}
static void hzz_destroy(hot_index *hi) {
    hzz_impl *m = (hzz_impl *)hi->impl;
    zzf_destroy(&m->tree);
    hs_destroy(&m->slab);
    free(m);
}

static const hot_index_vt HZZ_STATIC_VT = {
    "hot_zz_static", true,
    hzz_find, hzz_find_ro, hzz_hdr, hzz_val,
    hzz_insert, hzz_erase, hzz_erase_handle,
    hzz_sample, hzz_iter_range, hzz_range_summary,
    hzz_notify_heat, hzz_shrink,
    hzz_count, hzz_dram, hzz_bpr, hzz_validate, hzz_destroy
};

static const hot_index_vt HZZ_ADAPT_VT = {
    "hot_zz_adaptive", true,
    hzz_find, hzz_find_ro, hzz_hdr, hzz_val,
    hzz_insert, hzz_erase, hzz_erase_handle,
    hzz_sample, hzz_iter_range, hzz_range_summary,
    hzz_notify_heat, hzz_shrink,
    hzz_count, hzz_dram, hzz_bpr, hzz_validate, hzz_destroy
};

hot_index *hot_zz_create(hot_kind kind, uint32_t max_val, size_t init_cap, uint64_t seed) {
    hot_index *hi = (hot_index *)calloc(1, sizeof *hi);
    hzz_impl *m = (hzz_impl *)calloc(1, sizeof *m);
    if (!hi || !m) abort();
    hs_init(&m->slab, max_val);
    m->adaptive = (kind == HOT_ZZ_ADAPTIVE);
    size_t res = init_cap < 512u ? init_cap : 512u;
    zzf_init(&m->tree, m->adaptive ? ZZF_LEARNED : ZZF_ZIPZIP, res, seed,
             (double)(init_cap > 256 ? init_cap * 4 : 4096));
    hi->kind = kind;
    hi->max_val = max_val;
    hi->vt = m->adaptive ? &HZZ_ADAPT_VT : &HZZ_STATIC_VT;
    hi->impl = m;
    return hi;
}
