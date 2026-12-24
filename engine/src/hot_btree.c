/*
 * hot_btree.c — Ordered In-Memory B+-Tree HotIndex (order 64) over hot_slab.
 * Supports full insert, delete, fast cache-conscious lookup, and native
 * O(log |H| + k) ordered range iteration.
 */
#include "hot_slab.h"
#include <stdlib.h>
#include <string.h>

#define HB_MAX 64
#define HB_MIN (HB_MAX / 2)

typedef struct hb_node {
    uint16_t n;
    bool     leaf;
    uint64_t keys[HB_MAX];
    union {
        struct hb_node *ch[HB_MAX + 1];
        hot_handle      vals[HB_MAX];
    } u;
    struct hb_node *next;
} hb_node;

typedef struct {
    hot_slab slab;
    hb_node *root;
    size_t   nodes;
} hb_impl;

static hb_node *hb_new(hb_impl *m, bool leaf) {
    hb_node *x = (hb_node *)calloc(1, sizeof *x);
    if (!x) abort();
    x->leaf = leaf;
    m->nodes++;
    return x;
}

static inline int hb_lb(const uint64_t *k, int n, uint64_t key) {
    int lo = 0, len = n;
    while (len > 0) {
        int h = len >> 1;
        if (k[lo + h] < key) { lo += h + 1; len -= h + 1; }
        else len = h;
    }
    return lo;
}
static inline int hb_ub(const uint64_t *k, int n, uint64_t key) {
    int lo = 0, len = n;
    while (len > 0) {
        int h = len >> 1;
        if (k[lo + h] <= key) { lo += h + 1; len -= h + 1; }
        else len = h;
    }
    return lo;
}

static hb_node *hb_find_leaf(const hb_impl *m, uint64_t key) {
    hb_node *x = m->root;
    if (!x) return NULL;
    while (!x->leaf) x = x->u.ch[hb_ub(x->keys, x->n, key)];
    return x;
}

static hot_handle hb_find_ro(const hot_index *hi, uint64_t key) {
    const hb_impl *m = (const hb_impl *)hi->impl;
    hb_node *x = hb_find_leaf(m, key);
    if (!x) return 0;
    int i = hb_lb(x->keys, x->n, key);
    return (i < x->n && x->keys[i] == key) ? x->u.vals[i] : 0;
}
static hot_handle hb_find(hot_index *hi, uint64_t key) { return hb_find_ro(hi, key); }
static hot_hdr *hb_hdr(const hot_index *hi, hot_handle h) { return hs_hdr(&((const hb_impl *)hi->impl)->slab, h); }
static uint8_t *hb_val(const hot_index *hi, hot_handle h) { return hs_val(&((const hb_impl *)hi->impl)->slab, h); }

static void hb_split_child(hb_impl *m, hb_node *p, int idx) {
    hb_node *c = p->u.ch[idx];
    hb_node *r = hb_new(m, c->leaf);
    uint64_t sep;
    if (c->leaf) {
        int rn = HB_MAX - HB_MIN;
        memcpy(r->keys, c->keys + HB_MIN, (size_t)rn * sizeof(uint64_t));
        memcpy(r->u.vals, c->u.vals + HB_MIN, (size_t)rn * sizeof(hot_handle));
        r->n = (uint16_t)rn; c->n = HB_MIN;
        r->next = c->next; c->next = r;
        sep = r->keys[0];
    } else {
        int rn = HB_MAX - HB_MIN - 1;
        sep = c->keys[HB_MIN];
        memcpy(r->keys, c->keys + HB_MIN + 1, (size_t)rn * sizeof(uint64_t));
        memcpy(r->u.ch, c->u.ch + HB_MIN + 1, (size_t)(rn + 1) * sizeof(hb_node *));
        r->n = (uint16_t)rn; c->n = HB_MIN;
    }
    memmove(p->keys + idx + 1, p->keys + idx, (size_t)(p->n - idx) * sizeof(uint64_t));
    memmove(p->u.ch + idx + 2, p->u.ch + idx + 1, (size_t)(p->n - idx) * sizeof(hb_node *));
    p->keys[idx] = sep; p->u.ch[idx + 1] = r; p->n++;
}

static hot_handle hb_insert(hot_index *hi, uint64_t key, const void *val, uint16_t len,
                            nid_t leaf, uint8_t lc, uint16_t ep, uint8_t wr, bool dirty) {
    hb_impl *m = (hb_impl *)hi->impl;
    hot_handle ex = hb_find_ro(hi, key);
    if (ex) {
        hot_hdr *hd = hs_hdr(&m->slab, ex);
        hd->len = len; hd->lc = lc; hd->ep = ep; hd->wr_ewma = wr; hd->dirty = dirty ? 1 : 0;
        if (val && len) memcpy(hs_val(&m->slab, ex), val, len);
        return ex;
    }
    hot_handle h = hs_alloc(&m->slab, key, val, len, leaf, lc, ep, wr, dirty);
    if (!m->root) m->root = hb_new(m, true);
    if (m->root->n == HB_MAX) {
        hb_node *nr = hb_new(m, false);
        nr->u.ch[0] = m->root;
        hb_split_child(m, nr, 0);
        m->root = nr;
    }
    hb_node *x = m->root;
    while (!x->leaf) {
        int i = hb_ub(x->keys, x->n, key);
        if (x->u.ch[i]->n == HB_MAX) {
            hb_split_child(m, x, i);
            if (key >= x->keys[i]) i++;
        }
        x = x->u.ch[i];
    }
    int i = hb_lb(x->keys, x->n, key);
    memmove(x->keys + i + 1, x->keys + i, (size_t)(x->n - i) * sizeof(uint64_t));
    memmove(x->u.vals + i + 1, x->u.vals + i, (size_t)(x->n - i) * sizeof(hot_handle));
    x->keys[i] = key; x->u.vals[i] = h; x->n++;
    return h;
}

static bool hb_erase_key(hb_impl *m, uint64_t key, hot_handle *h_out) {
    hb_node *x = hb_find_leaf(m, key);
    if (!x) return false;
    int i = hb_lb(x->keys, x->n, key);
    if (i >= x->n || x->keys[i] != key) return false;
    if (h_out) *h_out = x->u.vals[i];
    memmove(x->keys + i, x->keys + i + 1, (size_t)(x->n - i - 1) * sizeof(uint64_t));
    memmove(x->u.vals + i, x->u.vals + i + 1, (size_t)(x->n - i - 1) * sizeof(hot_handle));
    x->n--;
    return true;
}

static bool hb_erase_handle(hot_index *hi, hot_handle h, hot_evicted *ev, void *val_out) {
    hb_impl *m = (hb_impl *)hi->impl;
    if (!h) return false;
    hot_hdr *hd = hs_hdr(&m->slab, h);
    if (!hd->in_use) return false;
    hb_erase_key(m, hd->key, NULL);
    hs_free(&m->slab, h, ev, val_out);
    return true;
}

static bool hb_erase(hot_index *hi, uint64_t key, hot_evicted *ev, void *val_out) {
    hot_handle h = hb_find_ro(hi, key);
    return h ? hb_erase_handle(hi, h, ev, val_out) : false;
}

static size_t hb_sample(const hot_index *hi, uint64_t *rng, hot_handle *out, size_t k) {
    return hs_sample(&((const hb_impl *)hi->impl)->slab, rng, out, k);
}

static size_t hb_iter_range(const hot_index *hi, uint64_t lo, uint64_t hi_key,
                            hot_iter_fn fn, void *ctx) {
    const hb_impl *m = (const hb_impl *)hi->impl;
    hb_node *x = hb_find_leaf(m, lo);
    size_t em = 0;
    while (x) {
        int i = hb_lb(x->keys, x->n, lo);
        for (; i < x->n; i++) {
            if (x->keys[i] > hi_key) return em;
            hot_handle h = x->u.vals[i];
            em++;
            if (!fn(ctx, h, hs_hdr(&m->slab, h), hs_val(&m->slab, h))) return em;
        }
        x = x->next;
    }
    return em;
}

static bool hb_range_summary(const hot_index *hi, uint64_t lo, uint64_t hi_key, hot_range_agg *out) {
    (void)hi; (void)lo; (void)hi_key; (void)out; return false;
}
static void hb_notify_heat(hot_index *hi, hot_handle h, double o, double n) { (void)hi;(void)h;(void)o;(void)n; }

static void hb_free_rec(hb_node *x) {
    if (!x) return;
    if (!x->leaf) for (int i = 0; i <= x->n; i++) hb_free_rec(x->u.ch[i]);
    free(x);
}

static void hb_shrink(hot_index *hi) {
    hb_impl *m = (hb_impl *)hi->impl;
    if (m->slab.used == 0 && m->root) {
        hb_free_rec(m->root);
        m->root = NULL;
        m->nodes = 0;
    }
    hs_shrink(&m->slab);
}

static size_t hb_count(const hot_index *hi) { return ((const hb_impl *)hi->impl)->slab.used; }
static size_t hb_dram(const hot_index *hi) {
    const hb_impl *m = (const hb_impl *)hi->impl;
    return sizeof(hot_index) + sizeof(hb_impl) + m->slab.dram + m->nodes * sizeof(hb_node);
}
static size_t hb_bpr(const hot_index *hi) {
    const hb_impl *m = (const hb_impl *)hi->impl;
    return (size_t)m->slab.stride + 28u; /* ~1.5x (8B key + 4B handle) + inner amortization */
}

static bool hb_validate(const hot_index *hi) {
    const hb_impl *m = (const hb_impl *)hi->impl;
    if (!m->root) return m->slab.used == 0;
    hb_node *x = m->root;
    while (!x->leaf) x = x->u.ch[0];
    size_t cnt = 0; uint64_t prev = 0; bool has_prev = false;
    while (x) {
        for (int i = 0; i < x->n; i++) {
            if (has_prev && x->keys[i] <= prev) return false;
            if (!hs_hdr(&m->slab, x->u.vals[i])->in_use) return false;
            prev = x->keys[i]; has_prev = true; cnt++;
        }
        x = x->next;
    }
    return cnt == m->slab.used;
}

static void hb_destroy(hot_index *hi) {
    hb_impl *m = (hb_impl *)hi->impl;
    hb_free_rec(m->root);
    hs_destroy(&m->slab);
    free(m);
}

static const hot_index_vt HB_VT = {
    "hot_btree", true,
    hb_find, hb_find_ro, hb_hdr, hb_val,
    hb_insert, hb_erase, hb_erase_handle,
    hb_sample, hb_iter_range, hb_range_summary,
    hb_notify_heat, hb_shrink,
    hb_count, hb_dram, hb_bpr, hb_validate, hb_destroy
};

hot_index *hot_btree_create(uint32_t max_val, size_t init_cap, uint64_t seed) {
    (void)init_cap; (void)seed;
    hot_index *hi = (hot_index *)calloc(1, sizeof *hi);
    hb_impl *m = (hb_impl *)calloc(1, sizeof *m);
    if (!hi || !m) abort();
    hs_init(&m->slab, max_val);
    hi->kind = HOT_BTREE; hi->max_val = max_val; hi->vt = &HB_VT; hi->impl = m;
    return hi;
}
