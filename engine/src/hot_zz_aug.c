/*
 * hot_zz_aug.c — Augmented Adaptive 2-Rank Zip-Zip Tree HotIndex (HOT_ZZ_AUG).
 *
 * Maintains exact Tarjan-Levy-Timmel / Gila-Goodrich-Tarjan 2-rank (r1, r2)
 * Zip-Zip heap ordering with online frequency bias r1 = geo + bias(t), PLUS
 * augmented subtree aggregates:
 *   - sub_count, sub_dirty, sub_bytes, sub_heat, min_key, max_key
 * Enables:
 *   - O(log |H|) range_summary(lo, hi) (lets clean range scans skip hot-tier probing!)
 *   - O(log |H| + k) ordered iter_range(lo, hi)
 *   - Distribution-sensitive depth with oblivious randomized geometric sampling
 */
#include "hot_slab.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint64_t   key;
    uint64_t   min_k;
    uint64_t   max_k;
    hot_handle handle;
    uint32_t   left, right;
    uint32_t   rank;        /* (r1 << 24) | r2 */
    uint32_t   geo_bias;    /* geo:8 | bias:8 | dirty_bit:1 */
    uint32_t   sub_count;
    uint32_t   sub_dirty;
    uint32_t   sub_bytes;
    float      self_heat;
    float      sub_heat;
} zza_node; /* 64 bytes: exactly 1 cache line */

typedef struct {
    hot_slab  slab;
    zza_node *pool;
    uint32_t  cap, used, free_head, root;
    uint32_t  size;
    uint64_t  rng;
    uint32_t  sample_countdown;
    uint32_t  rec_bytes;
} zza_impl;

static inline uint32_t zza_geo(uint32_t gb)   { return gb & 0xFFu; }
static inline uint32_t zza_bias(uint32_t gb)  { return (gb >> 8) & 0xFFu; }
static inline uint32_t zza_dirty(uint32_t gb) { return (gb >> 16) & 1u; }
static inline uint32_t zza_pack_gb(uint32_t g, uint32_t b, uint32_t d) {
    return (g & 0xFFu) | ((b & 0xFFu) << 8) | ((d & 1u) << 16);
}
static inline uint32_t zza_pack_rank(uint32_t geo, uint32_t bias, uint32_t r2) {
    uint32_t r1 = geo + bias;
    if (r1 > 255u) r1 = 255u;
    return (r1 << 24) | (r2 & 0xFFFFFFu);
}

static inline uint32_t zza_geom(uint64_t *rng) {
    uint64_t x = hs_mix((*rng)++);
    uint32_t g = 0;
    while ((x & 1u) && g < 63u) { g++; x >>= 1; }
    return g;
}

static inline uint32_t zza_skip(uint64_t *rng) {
    /* Oblivious geometric skip with mean 8 (3-bit chunks) */
    uint32_t s = 1;
    for (;;) {
        uint64_t r = hs_mix((*rng)++);
        for (unsigned rem = 64u; rem >= 3u; rem -= 3u) {
            if ((r & 7u) == 0u) return s;
            s++;
            r >>= 3;
        }
    }
}

static inline void pull(zza_impl *m, uint32_t id) {
    if (!id) return;
    zza_node *x = &m->pool[id];
    uint32_t l = x->left, r = x->right;
    x->min_k = l ? m->pool[l].min_k : x->key;
    x->max_k = r ? m->pool[r].max_k : x->key;
    x->sub_count = 1u + (l ? m->pool[l].sub_count : 0u) + (r ? m->pool[r].sub_count : 0u);
    x->sub_dirty = zza_dirty(x->geo_bias)
                 + (l ? m->pool[l].sub_dirty : 0u) + (r ? m->pool[r].sub_dirty : 0u);
    x->sub_bytes = m->rec_bytes
                 + (l ? m->pool[l].sub_bytes : 0u) + (r ? m->pool[r].sub_bytes : 0u);
    x->sub_heat  = x->self_heat
                 + (l ? m->pool[l].sub_heat : 0.0f) + (r ? m->pool[r].sub_heat : 0.0f);
}

static uint32_t zza_alloc(zza_impl *m) {
    if (m->free_head) {
        uint32_t id = m->free_head;
        m->free_head = m->pool[id].right;
        return id;
    }
    if (m->used >= m->cap) {
        uint32_t nc = m->cap ? m->cap * 2u : 256u;
        m->pool = (zza_node *)realloc(m->pool, (size_t)nc * sizeof(zza_node));
        if (!m->pool) abort();
        m->cap = nc;
    }
    return m->used++;
}

static void split_zz(zza_impl *m, uint32_t cur, uint64_t key, uint32_t *L, uint32_t *R) {
    if (!cur) { *L = *R = 0; return; }
    if (m->pool[cur].key < key) {
        split_zz(m, m->pool[cur].right, key, &m->pool[cur].right, R);
        pull(m, cur);
        *L = cur;
    } else {
        split_zz(m, m->pool[cur].left, key, L, &m->pool[cur].left);
        pull(m, cur);
        *R = cur;
    }
}

static uint32_t merge_zz(zza_impl *m, uint32_t l, uint32_t r) {
    if (!l || !r) return l ? l : r;
    /* Exact Zip-Zip tie-breaking: smaller key (left) wins equal rank */
    if (m->pool[l].rank >= m->pool[r].rank) {
        m->pool[l].right = merge_zz(m, m->pool[l].right, r);
        pull(m, l);
        return l;
    }
    m->pool[r].left = merge_zz(m, l, m->pool[r].left);
    pull(m, r);
    return r;
}

static uint32_t attach_rec(zza_impl *m, uint32_t cur, uint32_t xid) {
    if (!cur) { pull(m, xid); return xid; }
    uint32_t xr = m->pool[xid].rank, cr = m->pool[cur].rank;
    uint64_t xk = m->pool[xid].key,  ck = m->pool[cur].key;
    if (xr > cr || (xr == cr && xk < ck)) {
        split_zz(m, cur, xk, &m->pool[xid].left, &m->pool[xid].right);
        pull(m, xid);
        return xid;
    }
    if (xk < ck) m->pool[cur].left  = attach_rec(m, m->pool[cur].left,  xid);
    else         m->pool[cur].right = attach_rec(m, m->pool[cur].right, xid);
    pull(m, cur);
    return cur;
}

static uint32_t detach_rec(zza_impl *m, uint32_t cur, uint64_t key, uint32_t *removed) {
    if (!cur) return 0;
    uint64_t ck = m->pool[cur].key;
    if (key < ck) {
        m->pool[cur].left = detach_rec(m, m->pool[cur].left, key, removed);
        pull(m, cur);
        return cur;
    }
    if (key > ck) {
        m->pool[cur].right = detach_rec(m, m->pool[cur].right, key, removed);
        pull(m, cur);
        return cur;
    }
    *removed = cur;
    uint32_t repl = merge_zz(m, m->pool[cur].left, m->pool[cur].right);
    m->pool[cur].left = 0;
    m->pool[cur].right = 0;
    return repl;
}

static bool update_path_rec(zza_impl *m, uint32_t cur, uint64_t key, float new_heat,
                            int dirty_set, uint32_t *found_id) {
    if (!cur) return false;
    uint64_t ck = m->pool[cur].key;
    bool ok;
    if (key < ck)      ok = update_path_rec(m, m->pool[cur].left, key, new_heat, dirty_set, found_id);
    else if (key > ck) ok = update_path_rec(m, m->pool[cur].right, key, new_heat, dirty_set, found_id);
    else {
        *found_id = cur;
        if (new_heat >= 0.0f) m->pool[cur].self_heat = new_heat;
        if (dirty_set >= 0) {
            uint32_t gb = m->pool[cur].geo_bias;
            m->pool[cur].geo_bias = zza_pack_gb(zza_geo(gb), zza_bias(gb), (uint32_t)dirty_set);
        }
        ok = true;
    }
    if (ok) pull(m, cur);
    return ok;
}

static hot_handle zza_find_ro(const hot_index *hi, uint64_t key) {
    const zza_impl *m = (const zza_impl *)hi->impl;
    uint32_t cur = m->root;
    while (cur) {
        uint64_t k = m->pool[cur].key;
        if (key < k) cur = m->pool[cur].left;
        else if (k < key) cur = m->pool[cur].right;
        else return m->pool[cur].handle;
    }
    return 0;
}

static hot_handle zza_find(hot_index *hi, uint64_t key) {
    zza_impl *m = (zza_impl *)hi->impl;
    uint32_t cur = m->root;
    while (cur) {
        uint64_t k = m->pool[cur].key;
        if (key < k) cur = m->pool[cur].left;
        else if (k < key) cur = m->pool[cur].right;
        else break;
    }
    if (!cur) return 0;
    hot_handle h = m->pool[cur].handle;
    /* Oblivious sampled adaptive promotion based on record's quarter-doubling lc */
    if (--m->sample_countdown == 0u) {
        m->sample_countdown = zza_skip(&m->rng);
        const hot_hdr *hd = hs_hdr(&m->slab, h);
        uint32_t gb = m->pool[cur].geo_bias;
        uint32_t cur_bias = zza_bias(gb);
        uint32_t target_bias = (hd->lc > 8u) ? ((uint32_t)(hd->lc - 8u) >> 2) : 0u;
        if (target_bias > 32u) target_bias = 32u;
        if (target_bias != cur_bias) {
            uint32_t rem = 0;
            m->root = detach_rec(m, m->root, key, &rem);
            if (rem) {
                uint32_t r2 = m->pool[rem].rank & 0xFFFFFFu;
                m->pool[rem].geo_bias = zza_pack_gb(zza_geo(gb), target_bias, zza_dirty(gb));
                m->pool[rem].rank = zza_pack_rank(zza_geo(gb), target_bias, r2);
                m->root = attach_rec(m, m->root, rem);
            }
        }
    }
    return h;
}

static hot_hdr *zza_hdr(const hot_index *hi, hot_handle h) { return hs_hdr(&((const zza_impl *)hi->impl)->slab, h); }
static uint8_t *zza_val(const hot_index *hi, hot_handle h) { return hs_val(&((const zza_impl *)hi->impl)->slab, h); }

static hot_handle zza_insert(hot_index *hi, uint64_t key, const void *val, uint16_t len,
                             nid_t leaf, uint8_t lc, uint16_t ep, uint8_t wr, bool dirty) {
    zza_impl *m = (zza_impl *)hi->impl;
    hot_handle ex = zza_find_ro(hi, key);
    if (ex) {
        hot_hdr *hd = hs_hdr(&m->slab, ex);
        hd->len = len; hd->lc = lc; hd->ep = ep; hd->wr_ewma = wr; hd->dirty = dirty ? 1 : 0;
        if (val && len) memcpy(hs_val(&m->slab, ex), val, len);
        uint32_t fid = 0;
        update_path_rec(m, m->root, key, -1.0f, dirty ? 1 : 0, &fid);
        return ex;
    }
    hot_handle h = hs_alloc(&m->slab, key, val, len, leaf, lc, ep, wr, dirty);
    uint32_t id = zza_alloc(m);
    uint32_t geo = zza_geom(&m->rng);
    uint32_t r2  = (uint32_t)(hs_mix(m->rng++) >> 40) & 0xFFFFFFu;
    uint32_t bias = (lc > 8u) ? ((uint32_t)(lc - 8u) >> 2) : 0u;
    if (bias > 32u) bias = 32u;
    zza_node *x = &m->pool[id];
    memset(x, 0, sizeof *x);
    x->key = key; x->min_k = key; x->max_k = key;
    x->handle = h;
    x->rank = zza_pack_rank(geo, bias, r2);
    x->geo_bias = zza_pack_gb(geo, bias, dirty ? 1u : 0u);
    m->root = attach_rec(m, m->root, id);
    m->size++;
    return h;
}

static bool zza_erase_handle(hot_index *hi, hot_handle h, hot_evicted *ev, void *val_out) {
    zza_impl *m = (zza_impl *)hi->impl;
    if (!h) return false;
    hot_hdr *hd = hs_hdr(&m->slab, h);
    if (!hd->in_use) return false;
    uint32_t rem = 0;
    m->root = detach_rec(m, m->root, hd->key, &rem);
    if (rem) {
        m->pool[rem].left = 0;
        m->pool[rem].right = m->free_head;
        m->free_head = rem;
        m->size--;
    }
    hs_free(&m->slab, h, ev, val_out);
    return true;
}

static bool zza_erase(hot_index *hi, uint64_t key, hot_evicted *ev, void *val_out) {
    hot_handle h = zza_find_ro(hi, key);
    return h ? zza_erase_handle(hi, h, ev, val_out) : false;
}

static size_t zza_sample(const hot_index *hi, uint64_t *rng, hot_handle *out, size_t k) {
    return hs_sample(&((const zza_impl *)hi->impl)->slab, rng, out, k);
}

static bool zza_iter_rec(const zza_impl *m, uint32_t cur, uint64_t lo, uint64_t hi_k,
                         hot_iter_fn fn, void *ctx, size_t *em) {
    if (!cur) return true;
    const zza_node *x = &m->pool[cur];
    if (x->max_k < lo || x->min_k > hi_k) return true;
    if (x->key > lo && !zza_iter_rec(m, x->left, lo, hi_k, fn, ctx, em)) return false;
    if (x->key >= lo && x->key <= hi_k) {
        (*em)++;
        if (!fn(ctx, x->handle, hs_hdr(&m->slab, x->handle), hs_val(&m->slab, x->handle))) return false;
    }
    if (x->key < hi_k && !zza_iter_rec(m, x->right, lo, hi_k, fn, ctx, em)) return false;
    return true;
}

static size_t zza_iter_range(const hot_index *hi, uint64_t lo, uint64_t hi_k,
                             hot_iter_fn fn, void *ctx) {
    const zza_impl *m = (const zza_impl *)hi->impl;
    size_t em = 0;
    zza_iter_rec(m, m->root, lo, hi_k, fn, ctx, &em);
    return em;
}

/* O(log |H|) augmented subtree range query! */
static void zza_agg_rec(const zza_impl *m, uint32_t cur, uint64_t lo, uint64_t hi_k,
                        hot_range_agg *out) {
    if (!cur) return;
    const zza_node *x = &m->pool[cur];
    if (x->max_k < lo || x->min_k > hi_k) return;
    if (x->min_k >= lo && x->max_k <= hi_k) {
        out->count += x->sub_count;
        out->dirty_count += x->sub_dirty;
        out->bytes += x->sub_bytes;
        out->heat_sum += (double)x->sub_heat;
        return;
    }
    if (x->key >= lo && x->key <= hi_k) {
        out->count += 1;
        out->dirty_count += zza_dirty(x->geo_bias);
        out->bytes += m->rec_bytes;
        out->heat_sum += (double)x->self_heat;
    }
    zza_agg_rec(m, x->left, lo, hi_k, out);
    zza_agg_rec(m, x->right, lo, hi_k, out);
}

static bool zza_range_summary(const hot_index *hi, uint64_t lo, uint64_t hi_k, hot_range_agg *out) {
    const zza_impl *m = (const zza_impl *)hi->impl;
    memset(out, 0, sizeof *out);
    zza_agg_rec(m, m->root, lo, hi_k, out);
    return true;
}

static void zza_notify_heat(hot_index *hi, hot_handle h, double old_r, double new_r) {
    (void)old_r;
    zza_impl *m = (zza_impl *)hi->impl;
    const hot_hdr *hd = hs_hdr(&m->slab, h);
    uint32_t fid = 0;
    update_path_rec(m, m->root, hd->key, (float)new_r, hd->dirty ? 1 : 0, &fid);
}

static void zza_shrink(hot_index *hi) {
    zza_impl *m = (zza_impl *)hi->impl;
    if (m->slab.used == 0 && m->cap > 256u) {
        m->cap = 256u;
        m->pool = (zza_node *)realloc(m->pool, (size_t)m->cap * sizeof(zza_node));
        m->used = 1u; m->free_head = 0; m->root = 0; m->size = 0;
    }
    hs_shrink(&m->slab);
}

static size_t zza_count(const hot_index *hi) { return ((const zza_impl *)hi->impl)->slab.used; }
static size_t zza_dram(const hot_index *hi) {
    const zza_impl *m = (const zza_impl *)hi->impl;
    return sizeof(hot_index) + sizeof(zza_impl) + m->slab.dram + (size_t)m->cap * sizeof(zza_node);
}
static size_t zza_bpr(const hot_index *hi) {
    return (size_t)((const zza_impl *)hi->impl)->slab.stride + sizeof(zza_node) + 8u;
}

static bool zza_val_rec(const zza_impl *m, uint32_t cur, bool hl, uint64_t lo, bool hh, uint64_t hi_k,
                        uint32_t *cnt_out, uint32_t *dirty_out) {
    if (!cur) { *cnt_out = 0; *dirty_out = 0; return true; }
    const zza_node *x = &m->pool[cur];
    if ((hl && x->key <= lo) || (hh && x->key >= hi_k)) return false;
    if (x->left  && !(m->pool[x->left].rank  <  x->rank)) return false;
    if (x->right && !(m->pool[x->right].rank <= x->rank)) return false;
    uint32_t lc = 0, ld = 0, rc = 0, rd = 0;
    if (!zza_val_rec(m, x->left,  hl, lo, true, x->key, &lc, &ld)) return false;
    if (!zza_val_rec(m, x->right, true, x->key, hh, hi_k, &rc, &rd)) return false;
    uint32_t exp_c = 1u + lc + rc;
    uint32_t exp_d = zza_dirty(x->geo_bias) + ld + rd;
    if (x->sub_count != exp_c || x->sub_dirty != exp_d) return false;
    *cnt_out = exp_c; *dirty_out = exp_d;
    return true;
}

static bool zza_validate(const hot_index *hi) {
    const zza_impl *m = (const zza_impl *)hi->impl;
    uint32_t c = 0, d = 0;
    return zza_val_rec(m, m->root, false, 0, false, 0, &c, &d) && c == m->slab.used && c == m->size;
}

static void zza_destroy(hot_index *hi) {
    zza_impl *m = (zza_impl *)hi->impl;
    free(m->pool);
    hs_destroy(&m->slab);
    free(m);
}

static const hot_index_vt ZZA_VT = {
    "hot_zz_aug", true,
    zza_find, zza_find_ro, zza_hdr, zza_val,
    zza_insert, zza_erase, zza_erase_handle,
    zza_sample, zza_iter_range, zza_range_summary,
    zza_notify_heat, zza_shrink,
    zza_count, zza_dram, zza_bpr, zza_validate, zza_destroy
};

hot_index *hot_zz_aug_create(uint32_t max_val, size_t init_cap, uint64_t seed) {
    (void)init_cap;
    hot_index *hi = (hot_index *)calloc(1, sizeof *hi);
    zza_impl *m = (zza_impl *)calloc(1, sizeof *m);
    if (!hi || !m) abort();
    hs_init(&m->slab, max_val);
    m->cap = 256u; m->used = 1u;
    m->pool = (zza_node *)calloc(m->cap, sizeof(zza_node));
    m->rng = seed ? seed : 0x22A06ull;
    m->sample_countdown = zza_skip(&m->rng);
    m->rec_bytes = (uint32_t)(m->slab.stride + sizeof(zza_node) + 8u);
    hi->kind = HOT_ZZ_AUG; hi->max_val = max_val; hi->vt = &ZZA_VT; hi->impl = m;
    return hi;
}
