/*
 * hot_hash.c — Open-addressing hash table HotIndex with shrinkable chunked slab.
 *
 * Key property for ADSE: when the cost controller shifts memory from the record
 * tier back to the page cache (State 1 -> 2), unused hash capacity and empty
 * slab chunks are reclaimed so real DRAM bytes return immediately to nstore.
 */
#include "hot_index.h"

#include <stdlib.h>
#include <string.h>

#define HH_CHUNK 64u

typedef struct {
    uint32_t   max_val;
    uint32_t   stride;       /* aligned sizeof(hot_hdr) + max_val */
    uint8_t  **chunks;
    uint32_t  *chunk_used;   /* live records per chunk */
    uint32_t   nchunks;
    uint32_t   cap_chunks;
    /* free list of 1-based handles */
    uint32_t  *fre;
    uint32_t   nfre, cap_fre;
    /* open addressing table: stores 1-based handle (0 = empty) */
    uint32_t  *idx;
    uint32_t   imask;        /* table_size - 1 */
    size_t     used;
    size_t     dram;
} hh_impl;

static inline uint64_t hh_mix(uint64_t x) {
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}

static inline hot_hdr *slot_hdr(const hh_impl *m, hot_handle h) {
    uint32_t i = h - 1u;
    return (hot_hdr *)(void *)(m->chunks[i / HH_CHUNK] + (size_t)(i % HH_CHUNK) * m->stride);
}

static inline uint8_t *slot_val(const hh_impl *m, hot_handle h) {
    return (uint8_t *)(slot_hdr(m, h) + 1);
}

static uint32_t *hh_probe(const hh_impl *m, uint64_t key) {
    uint32_t pos = (uint32_t)(hh_mix(key) >> 16) & m->imask;
    while (m->idx[pos] && slot_hdr(m, m->idx[pos])->key != key)
        pos = (pos + 1u) & m->imask;
    return &m->idx[pos];
}

static void hh_rehash(hh_impl *m, uint32_t new_size) {
    if (new_size < 128u) new_size = 128u;
    uint32_t *nidx = (uint32_t *)calloc(new_size, sizeof(uint32_t));
    if (!nidx) abort();
    uint32_t old_size = m->imask + 1u;
    uint32_t *old = m->idx;
    m->idx = nidx;
    m->imask = new_size - 1u;
    for (uint32_t i = 0; i < old_size; i++) {
        if (old[i]) *hh_probe(m, slot_hdr(m, old[i])->key) = old[i];
    }
    free(old);
    m->dram = m->dram - (size_t)old_size * 4u + (size_t)new_size * 4u;
}

static void hh_grow_chunk(hh_impl *m) {
    if (m->nchunks == m->cap_chunks) {
        uint32_t nc = m->cap_chunks ? m->cap_chunks * 2u : 16u;
        m->chunks = (uint8_t **)realloc(m->chunks, (size_t)nc * sizeof(uint8_t *));
        m->chunk_used = (uint32_t *)realloc(m->chunk_used, (size_t)nc * sizeof(uint32_t));
        if (!m->chunks || !m->chunk_used) abort();
        m->dram += (size_t)(nc - m->cap_chunks) * (sizeof(uint8_t *) + sizeof(uint32_t));
        m->cap_chunks = nc;
    }
    uint32_t ci = m->nchunks++;
    m->chunks[ci] = (uint8_t *)calloc(HH_CHUNK, m->stride);
    if (!m->chunks[ci]) abort();
    m->chunk_used[ci] = 0;
    m->dram += (size_t)HH_CHUNK * m->stride;

    uint32_t need_fre = m->nchunks * HH_CHUNK;
    if (need_fre > m->cap_fre) {
        uint32_t nf = m->cap_fre ? m->cap_fre * 2u : 128u;
        while (nf < need_fre) nf *= 2u;
        m->fre = (uint32_t *)realloc(m->fre, (size_t)nf * sizeof(uint32_t));
        if (!m->fre) abort();
        m->dram += (size_t)(nf - m->cap_fre) * sizeof(uint32_t);
        m->cap_fre = nf;
    }
    uint32_t base = ci * HH_CHUNK + 1u;
    for (uint32_t i = HH_CHUNK; i-- > 0;) m->fre[m->nfre++] = base + i;
}

static hot_handle hh_find(hot_index *hi, uint64_t key) {
    const hh_impl *m = (const hh_impl *)hi->impl;
    return m->used ? *hh_probe(m, key) : 0;
}

static hot_handle hh_find_ro(const hot_index *hi, uint64_t key) {
    const hh_impl *m = (const hh_impl *)hi->impl;
    return m->used ? *hh_probe(m, key) : 0;
}

static hot_hdr *hh_hdr(const hot_index *hi, hot_handle h) {
    return slot_hdr((const hh_impl *)hi->impl, h);
}

static uint8_t *hh_val(const hot_index *hi, hot_handle h) {
    return slot_val((const hh_impl *)hi->impl, h);
}

static hot_handle hh_insert(hot_index *hi, uint64_t key, const void *val, uint16_t len,
                            nid_t leaf, uint8_t lc, uint16_t ep, uint8_t wr_ewma, bool dirty) {
    hh_impl *m = (hh_impl *)hi->impl;
    if ((m->used + 1u) * 4u > (size_t)(m->imask + 1u) * 3u)
        hh_rehash(m, (m->imask + 1u) * 2u);

    uint32_t *p = hh_probe(m, key);
    if (*p) {
        hot_handle h = *p;
        hot_hdr *hd = slot_hdr(m, h);
        hd->len = len;
        hd->owner_leaf = leaf;
        hd->lc = lc;
        hd->ep = ep;
        hd->wr_ewma = wr_ewma;
        hd->dirty = dirty ? 1 : 0;
        if (val && len) memcpy(slot_val(m, h), val, len);
        return h;
    }

    if (m->nfre == 0) hh_grow_chunk(m);
    hot_handle h = m->fre[--m->nfre];
    uint32_t ci = (h - 1u) / HH_CHUNK;
    m->chunk_used[ci]++;
    hot_hdr *hd = slot_hdr(m, h);
    hd->key = key;
    hd->owner_leaf = leaf;
    hd->leaf_prev = 0;
    hd->leaf_next = 0;
    hd->len = len;
    hd->ep = ep;
    hd->lc = lc;
    hd->dirty = dirty ? 1 : 0;
    hd->wr_ewma = wr_ewma;
    hd->in_use = 1;
    if (val && len) memcpy(slot_val(m, h), val, len);
    *p = h;
    m->used++;
    return h;
}

static void hh_unindex(hh_impl *m, uint64_t key) {
    uint32_t h = (uint32_t)(hh_probe(m, key) - m->idx);
    if (!m->idx[h]) return;
    uint32_t i = h;
    for (;;) {
        i = (i + 1u) & m->imask;
        if (!m->idx[i]) break;
        uint32_t home = (uint32_t)(hh_mix(slot_hdr(m, m->idx[i])->key) >> 16) & m->imask;
        if (((i - home) & m->imask) >= ((i - h) & m->imask)) {
            m->idx[h] = m->idx[i];
            h = i;
        }
    }
    m->idx[h] = 0;
}

static bool hh_erase_handle(hot_index *hi, hot_handle h, hot_evicted *ev, void *val_out) {
    hh_impl *m = (hh_impl *)hi->impl;
    if (!h) return false;
    hot_hdr *hd = slot_hdr(m, h);
    if (!hd->in_use) return false;
    if (ev) {
        ev->key = hd->key;
        ev->owner_leaf = hd->owner_leaf;
        ev->len = hd->len;
        ev->lc = hd->lc;
        ev->ep = hd->ep;
        ev->dirty = hd->dirty != 0;
    }
    if (val_out && hd->len) memcpy(val_out, slot_val(m, h), hd->len);
    hh_unindex(m, hd->key);
    hd->in_use = 0;
    hd->dirty = 0;
    uint32_t ci = (h - 1u) / HH_CHUNK;
    m->chunk_used[ci]--;
    m->fre[m->nfre++] = h;
    m->used--;
    return true;
}

static bool hh_erase(hot_index *hi, uint64_t key, hot_evicted *ev, void *val_out) {
    hot_handle h = hh_find(hi, key);
    return h ? hh_erase_handle(hi, h, ev, val_out) : false;
}

static size_t hh_sample(const hot_index *hi, uint64_t *rng, hot_handle *out, size_t k) {
    const hh_impl *m = (const hh_impl *)hi->impl;
    if (!m->used || !m->nchunks) return 0;
    uint32_t total = m->nchunks * HH_CHUNK;
    size_t got = 0;
    size_t tries = k * 8u + 16u;
    while (got < k && tries--) {
        uint64_t r = hh_mix((*rng)++);
        hot_handle h = (hot_handle)(r % total) + 1u;
        if (slot_hdr(m, h)->in_use) out[got++] = h;
    }
    return got;
}

typedef struct { uint64_t key; hot_handle h; } hh_pair;
static int hh_cmp_pair(const void *a, const void *b) {
    uint64_t x = ((const hh_pair *)a)->key, y = ((const hh_pair *)b)->key;
    return x < y ? -1 : x > y;
}

static size_t hh_iter_range(const hot_index *hi, uint64_t lo, uint64_t hi_key,
                            hot_iter_fn fn, void *ctx) {
    const hh_impl *m = (const hh_impl *)hi->impl;
    if (!m->used) return 0;
    hh_pair *arr = NULL;
    size_t n = 0, cap = 0;
    uint32_t total = m->nchunks * HH_CHUNK;
    for (uint32_t s = 1; s <= total; s++) {
        const hot_hdr *hd = slot_hdr(m, s);
        if (!hd->in_use) continue;
        if (hd->key >= lo && hd->key <= hi_key) {
            if (n == cap) {
                cap = cap ? cap * 2u : 32u;
                arr = (hh_pair *)realloc(arr, cap * sizeof *arr);
                if (!arr) abort();
            }
            arr[n++] = (hh_pair){hd->key, s};
        }
    }
    if (n > 1) qsort(arr, n, sizeof *arr, hh_cmp_pair);
    size_t emitted = 0;
    for (size_t i = 0; i < n; i++) {
        hot_handle h = arr[i].h;
        emitted++;
        if (!fn(ctx, h, slot_hdr(m, h), slot_val(m, h))) break;
    }
    free(arr);
    return emitted;
}

static bool hh_range_summary(const hot_index *hi, uint64_t lo, uint64_t hi_key,
                             hot_range_agg *out) {
    (void)hi; (void)lo; (void)hi_key; (void)out;
    return false; /* unordered hash table has no O(log n) range summary */
}

static void hh_notify_heat(hot_index *hi, hot_handle h, double o, double n) {
    (void)hi; (void)h; (void)o; (void)n;
}

/* Reclaim empty trailing chunks and shrink hash table when record tier contracts. */
static void hh_shrink(hot_index *hi) {
    hh_impl *m = (hh_impl *)hi->impl;
    /* Shrink hash index if <15% full and >256 slots */
    uint32_t tsz = m->imask + 1u;
    if (tsz > 256u && m->used * 7u < tsz) {
        uint32_t nsz = tsz / 2u;
        while (nsz > 256u && m->used * 4u < nsz) nsz /= 2u;
        hh_rehash(m, nsz);
    }
    /* Free completely empty trailing chunks (must filter freelist!) */
    uint32_t old_n = m->nchunks;
    while (m->nchunks > 0 && m->chunk_used[m->nchunks - 1u] == 0) {
        m->nchunks--;
        free(m->chunks[m->nchunks]);
        m->chunks[m->nchunks] = NULL;
        m->dram -= (size_t)HH_CHUNK * m->stride;
    }
    if (m->nchunks < old_n) {
        uint32_t max_h = m->nchunks * HH_CHUNK;
        uint32_t w = 0;
        for (uint32_t i = 0; i < m->nfre; i++) {
            if (m->fre[i] <= max_h) m->fre[w++] = m->fre[i];
        }
        m->nfre = w;
    }
}

void hot_hash_compact(hot_index *hi, void (*moved)(void *, uint32_t, hot_handle), void *ctx) {
    if (hi->kind != HOT_HASH) return;
    hh_impl *m = (hh_impl *)hi->impl;
    while (m->nchunks > 1 && m->nfre >= 2u * HH_CHUNK) {
        uint32_t base = (m->nchunks - 1u) * HH_CHUNK, w = 0;
        for (uint32_t i = 0; i < m->nfre; i++)
            if (m->fre[i] <= base) m->fre[w++] = m->fre[i];
        m->nfre = w;                     /* >= HH_CHUNK slots remain below the last chunk */
        for (uint32_t s = base + 1u; s <= base + HH_CHUNK; s++) {
            hot_hdr *o = slot_hdr(m, s);
            if (!o->in_use) continue;
            hot_handle h = m->fre[--m->nfre];
            *hh_probe(m, o->key) = h;    /* probe while the old slot still holds the key */
            memcpy(slot_hdr(m, h), o, m->stride);
            m->chunk_used[(h - 1u) / HH_CHUNK]++;
            if (o->leaf_next) slot_hdr(m, o->leaf_next)->leaf_prev = h;
            if (o->leaf_prev) slot_hdr(m, o->leaf_prev)->leaf_next = h;
            else moved(ctx, o->owner_leaf, h);
        }
        m->nchunks--;
        free(m->chunks[m->nchunks]);
        m->chunks[m->nchunks] = NULL;
        m->dram -= (size_t)HH_CHUNK * m->stride;
    }
}

static size_t hh_count(const hot_index *hi) { return ((const hh_impl *)hi->impl)->used; }
static size_t hh_dram(const hot_index *hi)  { return ((const hh_impl *)hi->impl)->dram; }
static size_t hh_bpr(const hot_index *hi) {
    const hh_impl *m = (const hh_impl *)hi->impl;
    /* Marginal byte cost per cached record: slab stride + ~1.6x hash slot (4B) + freelist (4B) */
    return (size_t)m->stride + 12u;
}

static bool hh_validate(const hot_index *hi) {
    const hh_impl *m = (const hh_impl *)hi->impl;
    size_t live = 0, indexed = 0;
    uint32_t total = m->nchunks * HH_CHUNK;
    for (uint32_t s = 1; s <= total; s++) {
        const hot_hdr *hd = slot_hdr(m, s);
        if (hd->in_use) {
            live++;
            if (*hh_probe(m, hd->key) != s) return false;
        }
    }
    for (uint32_t i = 0; i <= m->imask; i++) if (m->idx[i]) indexed++;
    return live == m->used && indexed == m->used && live + m->nfre == total;
}

static void hh_destroy(hot_index *hi) {
    hh_impl *m = (hh_impl *)hi->impl;
    for (uint32_t i = 0; i < m->nchunks; i++) free(m->chunks[i]);
    free(m->chunks);
    free(m->chunk_used);
    free(m->fre);
    free(m->idx);
    free(m);
}

static const hot_index_vt HH_VT = {
    "hot_hash", false,
    hh_find, hh_find_ro, hh_hdr, hh_val,
    hh_insert, hh_erase, hh_erase_handle,
    hh_sample, hh_iter_range, hh_range_summary,
    hh_notify_heat, hh_shrink,
    hh_count, hh_dram, hh_bpr, hh_validate, hh_destroy
};

hot_index *hot_hash_create(uint32_t max_val, size_t init_cap, uint64_t seed) {
    (void)init_cap; (void)seed;
    hot_index *hi = (hot_index *)calloc(1, sizeof *hi);
    hh_impl *m = (hh_impl *)calloc(1, sizeof *m);
    if (!hi || !m) abort();
    m->max_val = max_val;
    m->stride = (uint32_t)((sizeof(hot_hdr) + max_val + 7u) & ~7u);
    uint32_t isz = 128u;
    m->imask = isz - 1u;
    m->idx = (uint32_t *)calloc(isz, sizeof(uint32_t));
    if (!m->idx) abort();
    m->dram = sizeof(hot_index) + sizeof(hh_impl) + (size_t)isz * sizeof(uint32_t);
    hi->kind = HOT_HASH;
    hi->max_val = max_val;
    hi->vt = &HH_VT;
    hi->impl = m;
    return hi;
}
