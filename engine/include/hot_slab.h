/*
 * hot_slab.h — Shared shrinkable chunked record slab for HotIndex backends.
 * Guarantees identical payload memory layout & accounting across HOT_BTREE,
 * HOT_TREAP, HOT_ZZ_STATIC, HOT_ZZ_ADAPTIVE, and HOT_ZZ_AUG.
 */
#ifndef HOT_SLAB_H
#define HOT_SLAB_H

#include "hot_index.h"
#include <stdlib.h>
#include <string.h>

#define HS_CHUNK 64u

typedef struct {
    uint32_t   max_val;
    uint32_t   stride;
    uint8_t  **chunks;
    uint32_t  *chunk_used;
    uint32_t   nchunks, cap_chunks;
    uint32_t  *fre;
    uint32_t   nfre, cap_fre;
    size_t     used;
    size_t     dram;
} hot_slab;

static inline uint64_t hs_mix(uint64_t x) {
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}

static inline void hs_init(hot_slab *s, uint32_t max_val) {
    memset(s, 0, sizeof *s);
    s->max_val = max_val;
    s->stride = (uint32_t)((sizeof(hot_hdr) + max_val + 7u) & ~7u);
}

static inline void hs_destroy(hot_slab *s) {
    for (uint32_t i = 0; i < s->nchunks; i++) free(s->chunks[i]);
    free(s->chunks);
    free(s->chunk_used);
    free(s->fre);
    memset(s, 0, sizeof *s);
}

static inline hot_hdr *hs_hdr(const hot_slab *s, hot_handle h) {
    uint32_t i = h - 1u;
    return (hot_hdr *)(void *)(s->chunks[i / HS_CHUNK] + (size_t)(i % HS_CHUNK) * s->stride);
}

static inline uint8_t *hs_val(const hot_slab *s, hot_handle h) {
    return (uint8_t *)(hs_hdr(s, h) + 1);
}

static inline void hs_grow(hot_slab *s) {
    if (s->nchunks == s->cap_chunks) {
        uint32_t nc = s->cap_chunks ? s->cap_chunks * 2u : 16u;
        s->chunks = (uint8_t **)realloc(s->chunks, (size_t)nc * sizeof(uint8_t *));
        s->chunk_used = (uint32_t *)realloc(s->chunk_used, (size_t)nc * sizeof(uint32_t));
        if (!s->chunks || !s->chunk_used) abort();
        s->dram += (size_t)(nc - s->cap_chunks) * (sizeof(uint8_t *) + sizeof(uint32_t));
        s->cap_chunks = nc;
    }
    uint32_t ci = s->nchunks++;
    s->chunks[ci] = (uint8_t *)calloc(HS_CHUNK, s->stride);
    if (!s->chunks[ci]) abort();
    s->chunk_used[ci] = 0;
    s->dram += (size_t)HS_CHUNK * s->stride;

    uint32_t need_fre = s->nchunks * HS_CHUNK;
    if (need_fre > s->cap_fre) {
        uint32_t nf = s->cap_fre ? s->cap_fre * 2u : 128u;
        while (nf < need_fre) nf *= 2u;
        s->fre = (uint32_t *)realloc(s->fre, (size_t)nf * sizeof(uint32_t));
        if (!s->fre) abort();
        s->dram += (size_t)(nf - s->cap_fre) * sizeof(uint32_t);
        s->cap_fre = nf;
    }
    uint32_t base = ci * HS_CHUNK + 1u;
    for (uint32_t i = HS_CHUNK; i-- > 0;) s->fre[s->nfre++] = base + i;
}

static inline hot_handle hs_alloc(hot_slab *s, uint64_t key, const void *val, uint16_t len,
                                  nid_t leaf, uint8_t lc, uint16_t ep, uint8_t wr, bool dirty) {
    if (s->nfre == 0) hs_grow(s);
    hot_handle h = s->fre[--s->nfre];
    s->chunk_used[(h - 1u) / HS_CHUNK]++;
    hot_hdr *hd = hs_hdr(s, h);
    hd->key = key;
    hd->owner_leaf = leaf;
    hd->leaf_prev = 0;
    hd->leaf_next = 0;
    hd->len = len;
    hd->ep = ep;
    hd->lc = lc;
    hd->dirty = dirty ? 1 : 0;
    hd->wr_ewma = wr;
    hd->in_use = 1;
    if (val && len) memcpy(hs_val(s, h), val, len);
    s->used++;
    return h;
}

static inline void hs_free(hot_slab *s, hot_handle h, hot_evicted *ev, void *val_out) {
    hot_hdr *hd = hs_hdr(s, h);
    if (ev) {
        ev->key = hd->key;
        ev->owner_leaf = hd->owner_leaf;
        ev->len = hd->len;
        ev->lc = hd->lc;
        ev->ep = hd->ep;
        ev->dirty = hd->dirty != 0;
    }
    if (val_out && hd->len) memcpy(val_out, hs_val(s, h), hd->len);
    hd->in_use = 0;
    hd->dirty = 0;
    s->chunk_used[(h - 1u) / HS_CHUNK]--;
    s->fre[s->nfre++] = h;
    s->used--;
}

static inline void hs_shrink(hot_slab *s) {
    uint32_t old_n = s->nchunks;
    while (s->nchunks > 0 && s->chunk_used[s->nchunks - 1u] == 0) {
        s->nchunks--;
        free(s->chunks[s->nchunks]);
        s->chunks[s->nchunks] = NULL;
        s->dram -= (size_t)HS_CHUNK * s->stride;
    }
    if (s->nchunks < old_n) {
        uint32_t max_h = s->nchunks * HS_CHUNK;
        uint32_t w = 0;
        for (uint32_t i = 0; i < s->nfre; i++) {
            if (s->fre[i] <= max_h) s->fre[w++] = s->fre[i];
        }
        s->nfre = w;
    }
}

static inline size_t hs_sample(const hot_slab *s, uint64_t *rng, hot_handle *out, size_t k) {
    if (!s->used || !s->nchunks) return 0;
    uint32_t total = s->nchunks * HS_CHUNK;
    size_t got = 0, tries = k * 8u + 16u;
    while (got < k && tries--) {
        hot_handle h = (hot_handle)(hs_mix((*rng)++) % total) + 1u;
        if (hs_hdr(s, h)->in_use) out[got++] = h;
    }
    return got;
}

#endif /* HOT_SLAB_H */
