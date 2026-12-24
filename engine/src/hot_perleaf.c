/*
 * hot_perleaf.c — Per-Leaf Sorted Mini-Bucket HotIndex (Bf-Tree / szx style).
 * Records belonging to the same leaf are grouped in a sorted mini-bucket
 * (contiguous keys[] + handles[]), paired with a compact key -> leaf_id map
 * for O(1) point lookup without disk-tree descent.
 */
#include "hot_slab.h"
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint16_t    n, cap;
    uint32_t    pad;
    uint64_t   *keys;
    hot_handle *handles;
} pl_bkt;

typedef struct { nid_t leaf_id; uint32_t pad; pl_bkt *b; } pl_lslot;
typedef struct { uint64_t key; nid_t leaf_id; uint32_t used; } pl_kslot;

typedef struct {
    hot_slab  slab;
    pl_lslot *lmap; size_t lcap, ln;    /* leaf_id -> sorted mini-bucket */
    pl_kslot *kmap; size_t kcap, kn;    /* key -> leaf_id fast directory */
    size_t    bkt_bytes;
} pl_impl;

static inline size_t pl_lhash(nid_t id, size_t mask) {
    return (size_t)(((uint64_t)id * 0x9E3779B97F4A7C15ull) >> 40) & mask;
}
static inline size_t pl_khash(uint64_t key, size_t mask) {
    return (size_t)(hs_mix(key) >> 16) & mask;
}

static pl_bkt *lmap_get(const pl_impl *m, nid_t id) {
    if (!m->ln) return NULL;
    size_t mask = m->lcap - 1u;
    for (size_t i = pl_lhash(id, mask);; i = (i + 1u) & mask) {
        if (m->lmap[i].leaf_id == id) return m->lmap[i].b;
        if (!m->lmap[i].leaf_id) return NULL;
    }
}

static void lmap_put_raw(pl_lslot *t, size_t cap, nid_t id, pl_bkt *b) {
    size_t mask = cap - 1u;
    for (size_t i = pl_lhash(id, mask);; i = (i + 1u) & mask)
        if (!t[i].leaf_id || t[i].leaf_id == id) { t[i].leaf_id = id; t[i].b = b; return; }
}

static void lmap_set(pl_impl *m, nid_t id, pl_bkt *b) {
    if (2u * (m->ln + 1u) > m->lcap) {
        size_t nc = m->lcap ? m->lcap * 2u : 64u;
        pl_lslot *t = (pl_lslot *)calloc(nc, sizeof *t);
        if (!t) abort();
        for (size_t i = 0; i < m->lcap; i++)
            if (m->lmap[i].leaf_id) lmap_put_raw(t, nc, m->lmap[i].leaf_id, m->lmap[i].b);
        free(m->lmap); m->lmap = t; m->lcap = nc;
    }
    size_t mask = m->lcap - 1u;
    for (size_t i = pl_lhash(id, mask);; i = (i + 1u) & mask) {
        if (m->lmap[i].leaf_id == id) { m->lmap[i].b = b; return; }
        if (!m->lmap[i].leaf_id) { m->lmap[i].leaf_id = id; m->lmap[i].b = b; m->ln++; return; }
    }
}

static void lmap_del(pl_impl *m, nid_t id) {
    if (!m->ln) return;
    size_t mask = m->lcap - 1u, i = pl_lhash(id, mask);
    while (m->lmap[i].leaf_id != id) { if (!m->lmap[i].leaf_id) return; i = (i + 1u) & mask; }
    for (size_t j = i;;) {
        j = (j + 1u) & mask;
        if (!m->lmap[j].leaf_id) break;
        size_t home = pl_lhash(m->lmap[j].leaf_id, mask);
        bool mov = (j > i) ? (home <= i || home > j) : (home <= i && home > j);
        if (mov) { m->lmap[i] = m->lmap[j]; i = j; }
    }
    m->lmap[i].leaf_id = 0; m->lmap[i].b = NULL;
    m->ln--;
}

static void kmap_rehash(pl_impl *m, size_t nc) {
    if (nc < 128u) nc = 128u;
    pl_kslot *t = (pl_kslot *)calloc(nc, sizeof *t);
    if (!t) abort();
    size_t mask = nc - 1u;
    for (size_t i = 0; i < m->kcap; i++) {
        if (!m->kmap[i].used) continue;
        size_t p = pl_khash(m->kmap[i].key, mask);
        while (t[p].used) p = (p + 1u) & mask;
        t[p] = m->kmap[i];
    }
    free(m->kmap); m->kmap = t; m->kcap = nc;
}

static bool kmap_get(const pl_impl *m, uint64_t key, nid_t *leaf_out) {
    if (!m->kn) return false;
    size_t mask = m->kcap - 1u;
    for (size_t i = pl_khash(key, mask);; i = (i + 1u) & mask) {
        if (!m->kmap[i].used) return false;
        if (m->kmap[i].key == key) { *leaf_out = m->kmap[i].leaf_id; return true; }
    }
}

static void kmap_set(pl_impl *m, uint64_t key, nid_t leaf_id) {
    if (4u * (m->kn + 1u) > 3u * m->kcap) kmap_rehash(m, m->kcap ? m->kcap * 2u : 128u);
    size_t mask = m->kcap - 1u;
    for (size_t i = pl_khash(key, mask);; i = (i + 1u) & mask) {
        if (m->kmap[i].used && m->kmap[i].key == key) { m->kmap[i].leaf_id = leaf_id; return; }
        if (!m->kmap[i].used) { m->kmap[i] = (pl_kslot){key, leaf_id, 1}; m->kn++; return; }
    }
}

static void kmap_del(pl_impl *m, uint64_t key) {
    if (!m->kn) return;
    size_t mask = m->kcap - 1u, i = pl_khash(key, mask);
    while (m->kmap[i].used && m->kmap[i].key != key) i = (i + 1u) & mask;
    if (!m->kmap[i].used) return;
    for (size_t j = i;;) {
        j = (j + 1u) & mask;
        if (!m->kmap[j].used) break;
        size_t home = pl_khash(m->kmap[j].key, mask);
        bool mov = (j > i) ? (home <= i || home > j) : (home <= i && home > j);
        if (mov) { m->kmap[i] = m->kmap[j]; i = j; }
    }
    m->kmap[i].used = 0;
    m->kn--;
}

static int bkt_lb(const pl_bkt *b, uint64_t key) {
    int lo = 0, len = b->n;
    while (len > 0) {
        int h = len >> 1;
        if (b->keys[lo + h] < key) { lo += h + 1; len -= h + 1; }
        else len = h;
    }
    return lo;
}

static size_t bkt_mem(uint16_t cap) {
    return sizeof(pl_bkt) + (size_t)cap * (sizeof(uint64_t) + sizeof(hot_handle));
}

static pl_bkt *bkt_grow(pl_impl *m, pl_bkt *b, uint16_t nc) {
    if (!b) {
        b = (pl_bkt *)calloc(1, sizeof *b);
        b->keys = (uint64_t *)malloc((size_t)nc * sizeof(uint64_t));
        b->handles = (hot_handle *)malloc((size_t)nc * sizeof(hot_handle));
        if (!b || !b->keys || !b->handles) abort();
        b->cap = nc;
        m->bkt_bytes += bkt_mem(nc);
        return b;
    }
    m->bkt_bytes -= bkt_mem(b->cap);
    b->keys = (uint64_t *)realloc(b->keys, (size_t)nc * sizeof(uint64_t));
    b->handles = (hot_handle *)realloc(b->handles, (size_t)nc * sizeof(hot_handle));
    if (!b->keys || !b->handles) abort();
    b->cap = nc;
    m->bkt_bytes += bkt_mem(nc);
    return b;
}

static void bkt_free(pl_impl *m, pl_bkt *b) {
    m->bkt_bytes -= bkt_mem(b->cap);
    free(b->keys); free(b->handles); free(b);
}

static hot_handle pl_find_ro(const hot_index *hi, uint64_t key) {
    const pl_impl *m = (const pl_impl *)hi->impl;
    nid_t lid = 0;
    if (!kmap_get(m, key, &lid)) return 0;
    pl_bkt *b = lmap_get(m, lid);
    if (!b) return 0;
    int i = bkt_lb(b, key);
    return (i < b->n && b->keys[i] == key) ? b->handles[i] : 0;
}
static hot_handle pl_find(hot_index *hi, uint64_t key) { return pl_find_ro(hi, key); }
static hot_hdr *pl_hdr(const hot_index *hi, hot_handle h) { return hs_hdr(&((const pl_impl *)hi->impl)->slab, h); }
static uint8_t *pl_val(const hot_index *hi, hot_handle h) { return hs_val(&((const pl_impl *)hi->impl)->slab, h); }

static hot_handle pl_insert(hot_index *hi, uint64_t key, const void *val, uint16_t len,
                            nid_t leaf, uint8_t lc, uint16_t ep, uint8_t wr, bool dirty) {
    pl_impl *m = (pl_impl *)hi->impl;
    hot_handle ex = pl_find_ro(hi, key);
    if (ex) {
        hot_hdr *hd = hs_hdr(&m->slab, ex);
        hd->len = len; hd->lc = lc; hd->ep = ep; hd->wr_ewma = wr; hd->dirty = dirty ? 1 : 0;
        if (val && len) memcpy(hs_val(&m->slab, ex), val, len);
        return ex;
    }
    hot_handle h = hs_alloc(&m->slab, key, val, len, leaf, lc, ep, wr, dirty);
    pl_bkt *b = lmap_get(m, leaf);
    if (!b) { b = bkt_grow(m, NULL, 2); lmap_set(m, leaf, b); }
    else if (b->n == b->cap) b = bkt_grow(m, b, (uint16_t)(b->cap * 2u));
    int i = bkt_lb(b, key);
    memmove(b->keys + i + 1, b->keys + i, (size_t)(b->n - i) * sizeof(uint64_t));
    memmove(b->handles + i + 1, b->handles + i, (size_t)(b->n - i) * sizeof(hot_handle));
    b->keys[i] = key; b->handles[i] = h; b->n++;
    kmap_set(m, key, leaf);
    return h;
}

static bool pl_erase_handle(hot_index *hi, hot_handle h, hot_evicted *ev, void *val_out) {
    pl_impl *m = (pl_impl *)hi->impl;
    if (!h) return false;
    hot_hdr *hd = hs_hdr(&m->slab, h);
    if (!hd->in_use) return false;
    uint64_t key = hd->key;
    nid_t lid = hd->owner_leaf;
    pl_bkt *b = lmap_get(m, lid);
    if (b) {
        int i = bkt_lb(b, key);
        if (i < b->n && b->keys[i] == key) {
            memmove(b->keys + i, b->keys + i + 1, (size_t)(b->n - i - 1) * sizeof(uint64_t));
            memmove(b->handles + i, b->handles + i + 1, (size_t)(b->n - i - 1) * sizeof(hot_handle));
            b->n--;
            if (b->n == 0) { bkt_free(m, b); lmap_del(m, lid); }
            else if (b->cap > 4 && b->n * 4 < b->cap) bkt_grow(m, b, (uint16_t)(b->cap / 2u));
        }
    }
    kmap_del(m, key);
    hs_free(&m->slab, h, ev, val_out);
    return true;
}

static bool pl_erase(hot_index *hi, uint64_t key, hot_evicted *ev, void *val_out) {
    hot_handle h = pl_find_ro(hi, key);
    return h ? pl_erase_handle(hi, h, ev, val_out) : false;
}

static size_t pl_sample(const hot_index *hi, uint64_t *rng, hot_handle *out, size_t k) {
    return hs_sample(&((const pl_impl *)hi->impl)->slab, rng, out, k);
}

typedef struct { uint64_t k; hot_handle h; } pl_pair;
static int pl_pcmp(const void *a, const void *b) {
    uint64_t x = ((const pl_pair *)a)->k, y = ((const pl_pair *)b)->k;
    return x < y ? -1 : x > y;
}
static size_t pl_iter_range(const hot_index *hi, uint64_t lo, uint64_t hi_key,
                            hot_iter_fn fn, void *ctx) {
    const pl_impl *m = (const pl_impl *)hi->impl;
    if (!m->slab.used) return 0;
    pl_pair *arr = NULL; size_t n = 0, cap = 0;
    for (size_t s = 0; s < m->lcap; s++) {
        if (!m->lmap[s].leaf_id) continue;
        const pl_bkt *b = m->lmap[s].b;
        for (int i = bkt_lb(b, lo); i < b->n && b->keys[i] <= hi_key; i++) {
            if (n == cap) { cap = cap ? cap * 2u : 32u; arr = (pl_pair *)realloc(arr, cap * sizeof *arr); }
            arr[n++] = (pl_pair){b->keys[i], b->handles[i]};
        }
    }
    if (n > 1) qsort(arr, n, sizeof *arr, pl_pcmp);
    size_t em = 0;
    for (size_t i = 0; i < n; i++) {
        em++;
        if (!fn(ctx, arr[i].h, hs_hdr(&m->slab, arr[i].h), hs_val(&m->slab, arr[i].h))) break;
    }
    free(arr);
    return em;
}

static bool pl_range_summary(const hot_index *hi, uint64_t lo, uint64_t hi_key, hot_range_agg *out) {
    (void)hi; (void)lo; (void)hi_key; (void)out; return false;
}
static void pl_notify_heat(hot_index *hi, hot_handle h, double o, double n) { (void)hi;(void)h;(void)o;(void)n; }

static void pl_shrink(hot_index *hi) {
    pl_impl *m = (pl_impl *)hi->impl;
    if (m->kcap > 256u && m->kn * 7u < m->kcap) kmap_rehash(m, m->kcap / 2u);
    hs_shrink(&m->slab);
}

static size_t pl_count(const hot_index *hi) { return ((const pl_impl *)hi->impl)->slab.used; }
static size_t pl_dram(const hot_index *hi) {
    const pl_impl *m = (const pl_impl *)hi->impl;
    return sizeof(hot_index) + sizeof(pl_impl) + m->slab.dram + m->bkt_bytes
         + m->lcap * sizeof(pl_lslot) + m->kcap * sizeof(pl_kslot);
}
static size_t pl_bpr(const hot_index *hi) {
    const pl_impl *m = (const pl_impl *)hi->impl;
    return (size_t)m->slab.stride + 36u;
}
static bool pl_validate(const hot_index *hi) {
    const pl_impl *m = (const pl_impl *)hi->impl;
    size_t cnt = 0;
    for (size_t s = 0; s < m->lcap; s++) {
        if (!m->lmap[s].leaf_id) continue;
        const pl_bkt *b = m->lmap[s].b;
        for (int i = 0; i < b->n; i++) {
            if (i && b->keys[i - 1] >= b->keys[i]) return false;
            if (!hs_hdr(&m->slab, b->handles[i])->in_use) return false;
            cnt++;
        }
    }
    return cnt == m->slab.used && m->kn == m->slab.used;
}
static void pl_destroy(hot_index *hi) {
    pl_impl *m = (pl_impl *)hi->impl;
    for (size_t s = 0; s < m->lcap; s++) if (m->lmap[s].leaf_id) bkt_free(m, m->lmap[s].b);
    free(m->lmap); free(m->kmap);
    hs_destroy(&m->slab);
    free(m);
}

static const hot_index_vt PL_VT = {
    "hot_perleaf", false,
    pl_find, pl_find_ro, pl_hdr, pl_val,
    pl_insert, pl_erase, pl_erase_handle,
    pl_sample, pl_iter_range, pl_range_summary,
    pl_notify_heat, pl_shrink,
    pl_count, pl_dram, pl_bpr, pl_validate, pl_destroy
};

hot_index *hot_perleaf_create(uint32_t max_val, size_t init_cap, uint64_t seed) {
    (void)init_cap; (void)seed;
    hot_index *hi = (hot_index *)calloc(1, sizeof *hi);
    pl_impl *m = (pl_impl *)calloc(1, sizeof *m);
    if (!hi || !m) abort();
    hs_init(&m->slab, max_val);
    m->lcap = 64; m->lmap = (pl_lslot *)calloc(m->lcap, sizeof(pl_lslot));
    m->kcap = 128; m->kmap = (pl_kslot *)calloc(m->kcap, sizeof(pl_kslot));
    hi->kind = HOT_PER_LEAF; hi->max_val = max_val; hi->vt = &PL_VT; hi->impl = m;
    return hi;
}
