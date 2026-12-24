/*
 * hot_treap.c — Standard Randomized Treap HotIndex over hot_slab.
 * Arena-packed 24-byte treap nodes for fair comparison against Zip-Zip trees.
 */
#include "hot_slab.h"
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint64_t   key;
    uint32_t   prio;
    hot_handle handle;
    uint32_t   left, right;
} tr_node; /* 24 bytes */

typedef struct {
    hot_slab slab;
    tr_node *pool;
    uint32_t cap, used, free_head, root;
    uint64_t rng;
} tr_impl;

static uint32_t tr_alloc(tr_impl *m) {
    if (m->free_head) {
        uint32_t id = m->free_head;
        m->free_head = m->pool[id].right;
        return id;
    }
    if (m->used >= m->cap) {
        uint32_t nc = m->cap ? m->cap * 2u : 256u;
        m->pool = (tr_node *)realloc(m->pool, (size_t)nc * sizeof(tr_node));
        if (!m->pool) abort();
        m->cap = nc;
    }
    return m->used++;
}

static void tr_split(tr_impl *m, uint32_t t, uint64_t key, uint32_t *l, uint32_t *r) {
    if (!t) { *l = *r = 0; return; }
    if (m->pool[t].key < key) {
        tr_split(m, m->pool[t].right, key, &m->pool[t].right, r);
        *l = t;
    } else {
        tr_split(m, m->pool[t].left, key, l, &m->pool[t].left);
        *r = t;
    }
}

static uint32_t tr_merge(tr_impl *m, uint32_t l, uint32_t r) {
    if (!l || !r) return l ? l : r;
    if (m->pool[l].prio >= m->pool[r].prio) {
        m->pool[l].right = tr_merge(m, m->pool[l].right, r);
        return l;
    }
    m->pool[r].left = tr_merge(m, l, m->pool[r].left);
    return r;
}

static hot_handle tr_find_ro(const hot_index *hi, uint64_t key) {
    const tr_impl *m = (const tr_impl *)hi->impl;
    uint32_t cur = m->root;
    while (cur) {
        uint64_t k = m->pool[cur].key;
        if (key < k) cur = m->pool[cur].left;
        else if (k < key) cur = m->pool[cur].right;
        else return m->pool[cur].handle;
    }
    return 0;
}
static hot_handle tr_find(hot_index *hi, uint64_t key) { return tr_find_ro(hi, key); }
static hot_hdr *tr_hdr(const hot_index *hi, hot_handle h) { return hs_hdr(&((const tr_impl *)hi->impl)->slab, h); }
static uint8_t *tr_val(const hot_index *hi, hot_handle h) { return hs_val(&((const tr_impl *)hi->impl)->slab, h); }

static hot_handle tr_insert(hot_index *hi, uint64_t key, const void *val, uint16_t len,
                            nid_t leaf, uint8_t lc, uint16_t ep, uint8_t wr, bool dirty) {
    tr_impl *m = (tr_impl *)hi->impl;
    hot_handle ex = tr_find_ro(hi, key);
    if (ex) {
        hot_hdr *hd = hs_hdr(&m->slab, ex);
        hd->len = len; hd->lc = lc; hd->ep = ep; hd->wr_ewma = wr; hd->dirty = dirty ? 1 : 0;
        if (val && len) memcpy(hs_val(&m->slab, ex), val, len);
        return ex;
    }
    hot_handle h = hs_alloc(&m->slab, key, val, len, leaf, lc, ep, wr, dirty);
    uint32_t id = tr_alloc(m);
    m->pool[id] = (tr_node){key, (uint32_t)hs_mix(m->rng++), h, 0, 0};
    uint32_t l, r;
    tr_split(m, m->root, key, &l, &r);
    m->root = tr_merge(m, tr_merge(m, l, id), r);
    return h;
}

static bool tr_erase_key(tr_impl *m, uint64_t key) {
    uint32_t cur = m->root, prev = 0;
    while (cur && m->pool[cur].key != key) {
        prev = cur;
        cur = key < m->pool[cur].key ? m->pool[cur].left : m->pool[cur].right;
    }
    if (!cur) return false;
    uint32_t repl = tr_merge(m, m->pool[cur].left, m->pool[cur].right);
    if (!prev) m->root = repl;
    else if (key < m->pool[prev].key) m->pool[prev].left = repl;
    else m->pool[prev].right = repl;
    m->pool[cur].left = 0;
    m->pool[cur].right = m->free_head;
    m->free_head = cur;
    return true;
}

static bool tr_erase_handle(hot_index *hi, hot_handle h, hot_evicted *ev, void *val_out) {
    tr_impl *m = (tr_impl *)hi->impl;
    if (!h) return false;
    hot_hdr *hd = hs_hdr(&m->slab, h);
    if (!hd->in_use) return false;
    tr_erase_key(m, hd->key);
    hs_free(&m->slab, h, ev, val_out);
    return true;
}
static bool tr_erase(hot_index *hi, uint64_t key, hot_evicted *ev, void *val_out) {
    hot_handle h = tr_find_ro(hi, key);
    return h ? tr_erase_handle(hi, h, ev, val_out) : false;
}
static size_t tr_sample(const hot_index *hi, uint64_t *rng, hot_handle *out, size_t k) {
    return hs_sample(&((const tr_impl *)hi->impl)->slab, rng, out, k);
}

static bool tr_iter_rec(const tr_impl *m, uint32_t cur, uint64_t lo, uint64_t hi_key,
                        hot_iter_fn fn, void *ctx, size_t *em) {
    if (!cur) return true;
    const tr_node *x = &m->pool[cur];
    if (x->key > lo && !tr_iter_rec(m, x->left, lo, hi_key, fn, ctx, em)) return false;
    if (x->key >= lo && x->key <= hi_key) {
        (*em)++;
        if (!fn(ctx, x->handle, hs_hdr(&m->slab, x->handle), hs_val(&m->slab, x->handle))) return false;
    }
    if (x->key < hi_key && !tr_iter_rec(m, x->right, lo, hi_key, fn, ctx, em)) return false;
    return true;
}
static size_t tr_iter_range(const hot_index *hi, uint64_t lo, uint64_t hi_key,
                            hot_iter_fn fn, void *ctx) {
    const tr_impl *m = (const tr_impl *)hi->impl;
    size_t em = 0;
    tr_iter_rec(m, m->root, lo, hi_key, fn, ctx, &em);
    return em;
}
static bool tr_range_summary(const hot_index *hi, uint64_t lo, uint64_t hi_key, hot_range_agg *out) {
    (void)hi;(void)lo;(void)hi_key;(void)out; return false;
}
static void tr_notify_heat(hot_index *hi, hot_handle h, double o, double n) { (void)hi;(void)h;(void)o;(void)n; }

static void tr_shrink(hot_index *hi) {
    tr_impl *m = (tr_impl *)hi->impl;
    if (m->slab.used == 0 && m->cap > 256u) {
        m->cap = 256u;
        m->pool = (tr_node *)realloc(m->pool, (size_t)m->cap * sizeof(tr_node));
        m->used = 1; m->free_head = 0; m->root = 0;
    }
    hs_shrink(&m->slab);
}
static size_t tr_count(const hot_index *hi) { return ((const tr_impl *)hi->impl)->slab.used; }
static size_t tr_dram(const hot_index *hi) {
    const tr_impl *m = (const tr_impl *)hi->impl;
    return sizeof(hot_index) + sizeof(tr_impl) + m->slab.dram + (size_t)m->cap * sizeof(tr_node);
}
static size_t tr_bpr(const hot_index *hi) {
    return (size_t)((const tr_impl *)hi->impl)->slab.stride + sizeof(tr_node) + 8u;
}

static bool tr_val_rec(const tr_impl *m, uint32_t cur, bool hl, uint64_t lo, bool hh, uint64_t hi_k, size_t *cnt) {
    if (!cur) return true;
    const tr_node *x = &m->pool[cur];
    if ((hl && x->key <= lo) || (hh && x->key >= hi_k)) return false;
    if (x->left && m->pool[x->left].prio > x->prio) return false;
    if (x->right && m->pool[x->right].prio > x->prio) return false;
    if (!hs_hdr(&m->slab, x->handle)->in_use) return false;
    (*cnt)++;
    return tr_val_rec(m, x->left, hl, lo, true, x->key, cnt) &&
           tr_val_rec(m, x->right, true, x->key, hh, hi_k, cnt);
}
static bool tr_validate(const hot_index *hi) {
    const tr_impl *m = (const tr_impl *)hi->impl;
    size_t cnt = 0;
    return tr_val_rec(m, m->root, false, 0, false, 0, &cnt) && cnt == m->slab.used;
}
static void tr_destroy(hot_index *hi) {
    tr_impl *m = (tr_impl *)hi->impl;
    free(m->pool);
    hs_destroy(&m->slab);
    free(m);
}

static const hot_index_vt TR_VT = {
    "hot_treap", true,
    tr_find, tr_find_ro, tr_hdr, tr_val,
    tr_insert, tr_erase, tr_erase_handle,
    tr_sample, tr_iter_range, tr_range_summary,
    tr_notify_heat, tr_shrink,
    tr_count, tr_dram, tr_bpr, tr_validate, tr_destroy
};

hot_index *hot_treap_create(uint32_t max_val, size_t init_cap, uint64_t seed) {
    (void)init_cap;
    hot_index *hi = (hot_index *)calloc(1, sizeof *hi);
    tr_impl *m = (tr_impl *)calloc(1, sizeof *m);
    if (!hi || !m) abort();
    hs_init(&m->slab, max_val);
    m->cap = 256u; m->used = 1u;
    m->pool = (tr_node *)calloc(m->cap, sizeof(tr_node));
    m->rng = seed ? seed : 0x7BEA9ull;
    hi->kind = HOT_TREAP; hi->max_val = max_val; hi->vt = &TR_VT; hi->impl = m;
    return hi;
}
