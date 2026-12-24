/* cdb.c — see cdb.h. */
#include "cdb.h"
#include "wal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHUNK 64u                    /* record slots are allocated this many at a time */
#define PROWS 2
#define SAMPLE 8

struct cdb {
    cdb_config cfg;
    cbt *c; dbt *b; wal *w;
    int unsynced; bool replaying;
    /* record cache: slot arrays in chunks, plus an open-addressing index */
    uint32_t rec;                    /* slot bytes: key, len, dirty, value  */
    uint8_t **chunk; uint32_t nslot, used, cap;
    uint32_t *idx, imask;
    uint32_t *fre, nfre;
    /* frequency sketches: 4-bit per key, 8-bit per page */
    uint8_t *sk; uint32_t smask; uint8_t *pg; uint32_t pmask;
    uint64_t ops, reset_every, rng;
    size_t bytes; uint64_t nlog;
    cdb_stats s;
};
typedef struct { uint64_t key; uint16_t len; uint8_t dirty, on; } slot;

static void *xc(size_t n, size_t m) { void *p = calloc(n ? n : 1, m); if (!p) abort(); return p; }
static inline uint64_t mx(uint64_t x, uint64_t s) { x = (x ^ s) * 0xbf58476d1ce4e5b9ull; x ^= x >> 27; x *= 0x94d049bb133111ebull; return x ^ (x >> 31); }
static uint64_t rnd(cdb *d) { d->rng += 0x9E3779B97F4A7C15ull; return mx(d->rng, 0); }
static inline slot *S(const cdb *d, uint32_t i) { return (slot *)(void *)(d->chunk[i / CHUNK] + (size_t)(i % CHUNK) * d->rec); }
#define VAL(s) ((uint8_t *)(s) + sizeof(slot))

/* ---------------- tree dispatch ---------------- */

static bool t_get(cdb *d, uint64_t k, void *o, uint32_t *l) {
    if (d->c) return cbt_get(d->c, k, o, l);
    if (l) *l = d->cfg.max_val;
    return dbt_get(d->b, k, o);
}
static void t_put(cdb *d, uint64_t k, const void *v, uint32_t l) { if (d->c) cbt_put(d->c, k, v, l); else dbt_put(d->b, k, v); }
static void t_budget(cdb *d) {
    size_t left = d->cfg.budget > d->bytes ? d->cfg.budget - d->bytes : 0;
    if (d->c) cbt_set_budget(d->c, left); else dbt_set_budget(d->b, left);
}

/* ---------------- sketches ---------------- */

static uint32_t sk_touch(cdb *d, uint64_t key, bool inc) {
    uint32_t mn = 15; size_t row = ((size_t)d->smask + 1) / 2;
    for (uint32_t r = 0; r < 4; r++) {
        uint32_t i = (uint32_t)mx(key, 0x243f6a8885a308d3ull * (r + 1)) & d->smask;
        uint8_t *p = d->sk + r * row + i / 2; uint32_t sh = (i & 1) * 4, v = (*p >> sh) & 15;
        if (inc && v < 15) { v++; *p = (uint8_t)((*p & ~(15u << sh)) | (v << sh)); }
        if (v < mn) mn = v;
    }
    if (inc && ++d->ops >= d->reset_every) {
        d->ops = 0;
        for (size_t i = 0; i < 4 * row; i++) d->sk[i] = (d->sk[i] >> 1) & 0x77;
        for (size_t i = 0; i < PROWS * ((size_t)d->pmask + 1); i++) d->pg[i] >>= 1;
    }
    return mn;
}
static uint32_t pg_touch(cdb *d, nid_t id) {
    uint32_t mn = 255;
    for (uint32_t r = 0; r < PROWS; r++) {
        uint8_t *p = d->pg + (size_t)r * (d->pmask + 1) + ((uint32_t)mx(id, 0x13198a2e03707344ull * (r + 1)) & d->pmask);
        if (*p < 255) ++*p;
        if (*p < mn) mn = *p;
    }
    return mn;
}

/* ---------------- record cache ---------------- */

static uint32_t *find(const cdb *d, uint64_t k) {
    uint32_t h = (uint32_t)(mx(k, 0x9E37) >> 9) & d->imask;
    while (d->idx[h] && S(d, d->idx[h] - 1)->key != k) h = (h + 1) & d->imask;
    return &d->idx[h];
}
static void unindex(cdb *d, uint64_t k) {
    uint32_t h = (uint32_t)(find(d, k) - d->idx), i = h;
    for (;;) {
        i = (i + 1) & d->imask;
        if (!d->idx[i]) break;
        uint32_t w = (uint32_t)(mx(S(d, d->idx[i] - 1)->key, 0x9E37) >> 9) & d->imask;
        if (((i - w) & d->imask) >= ((i - h) & d->imask)) { d->idx[h] = d->idx[i]; h = i; }
    }
    d->idx[h] = 0;
}
static bool grow(cdb *d) {
    if (d->nslot >= d->cap) return false;
    if (3 * ((size_t)d->imask + 1) < 4 * (size_t)(d->nslot + CHUNK)) {
        uint32_t *o = d->idx, m = d->imask;
        d->imask = 2 * m + 1; d->idx = (uint32_t *)xc((size_t)d->imask + 1, 4); d->bytes += ((size_t)m + 1) * 4;
        for (uint32_t i = 0; i <= m; i++) if (o[i]) *find(d, S(d, o[i] - 1)->key) = o[i];
        free(o);
    }
    d->chunk = (uint8_t **)realloc(d->chunk, (d->nslot / CHUNK + 1) * sizeof *d->chunk);
    d->fre = (uint32_t *)realloc(d->fre, (size_t)(d->nslot + CHUNK) * 4);
    if (!d->chunk || !d->fre) abort();
    d->chunk[d->nslot / CHUNK] = (uint8_t *)xc(CHUNK, d->rec);
    for (uint32_t i = CHUNK; i-- > 0;) d->fre[d->nfre++] = d->nslot + i;
    d->nslot += CHUNK;
    d->bytes += CHUNK * (size_t)(d->rec + 4) + sizeof *d->chunk;
    t_budget(d);
    return true;
}
static void write_back(cdb *d, slot *s) { if (s->dirty) { s->dirty = 0; t_put(d, s->key, VAL(s), s->len); d->s.writebacks++; } }
static void evict(cdb *d, uint32_t i) {
    slot *s = S(d, i);
    write_back(d, s); unindex(d, s->key);
    s->on = 0; d->fre[d->nfre++] = i; d->used--;
}
/* The tree has just served key from a leaf page; decide whether to keep a copy. */
static void admit(cdb *d, uint64_t key, const void *v, uint32_t len, uint32_t f) {
    nid_t leaf; int n;
    if (d->c) cbt_last_leaf(d->c, &leaf, &n); else dbt_last_leaf(d->b, &leaf, &n);
    uint32_t pf = pg_touch(d, leaf);
    if (f < 2) return;
    if (d->cfg.kappa > 0 && (double)f * n < d->cfg.kappa * pf) { d->s.gate_rejects++; return; }
    if (!d->nfre && !grow(d)) {
        uint32_t bf = ~0u, b = 0;
        for (int i = 0; i < SAMPLE; i++) { uint32_t c = (uint32_t)(rnd(d) % d->nslot), g = S(d, c)->on ? sk_touch(d, S(d, c)->key, false) : 0; if (g < bf) { bf = g; b = c; } }
        if (f <= bf) { d->s.freq_rejects++; return; }
        if (S(d, b)->on) { evict(d, b); d->s.evictions++; }
    }
    uint32_t i = d->fre[--d->nfre]; slot *s = S(d, i);
    s->key = key; s->len = (uint16_t)len; s->dirty = 0; s->on = 1; memcpy(VAL(s), v, len);
    *find(d, key) = i + 1; d->used++; d->s.promotions++;
}
static void cache_init(cdb *d) {
    d->rec = (uint32_t)((sizeof(slot) + d->cfg.max_val + 7) & ~7u);
    size_t fixed = ns_pinned_bytes(cdb_store(d)) + ns_overhead_bytes(cdb_store(d));
    size_t freeb = d->cfg.budget > fixed + 65536 ? d->cfg.budget - fixed - 65536 : 0;
    size_t hot = (size_t)((double)freeb * d->cfg.cache_share);
    uint32_t w = 1024; while (w < hot / 20 && w < (1u << 22)) w *= 2;
    if (2 * (size_t)w > hot / 3) { while (w > 256 && 2 * (size_t)w > hot / 3) w /= 2; }
    uint32_t p = 1024; while (p < w && p < 16384) p *= 2;
    size_t sk = 2 * (size_t)w + PROWS * (size_t)p;
    if (hot < 4 * sk || hot < CHUNK * (size_t)d->rec * 2) return;            /* no room for a cache */
    d->smask = w - 1; d->pmask = p - 1; d->sk = (uint8_t *)xc(2 * (size_t)w, 1); d->pg = (uint8_t *)xc(PROWS * (size_t)p, 1);
    d->cap = (uint32_t)((hot - sk) / (d->rec + 4 + 8)) / CHUNK * CHUNK;     /* 8: index entry at load <= 3/4, averaged */
    d->imask = 127; d->idx = (uint32_t *)xc(128, 4);
    d->reset_every = 10ull * (d->cap > 64 ? d->cap : 64);
    d->bytes = sk + 128 * 4;
    t_budget(d);
}

/* ---------------- operations ---------------- */

static void logit(cdb *d, int op, uint64_t k, const void *v, uint32_t l) {
    if (d->replaying) return;
    wal_append(d->w, op, k, v, l);
    if ((++d->nlog & 1023) == 0) t_budget(d);          /* the page table grows with the tree */
    if (++d->unsynced >= d->cfg.sync_every) cdb_commit(d);
}
void cdb_commit(cdb *d) { wal_commit(d->w); d->unsynced = 0; }

bool cdb_get(cdb *d, uint64_t key, void *out, uint32_t *len) {
    uint8_t tmp[CBT_MAX_VAL]; uint32_t l = 0, f = 0;
    if (!out) out = tmp;
    if (d->cap) {
        f = sk_touch(d, key, true);
        uint32_t i = *find(d, key);
        if (i) { slot *s = S(d, i - 1); memcpy(out, VAL(s), s->len); if (len) *len = s->len; d->s.hits++; return true; }
    }
    if (!t_get(d, key, out, &l)) return false;
    if (len) *len = l;
    if (d->cap) admit(d, key, out, l, f);
    return true;
}
void cdb_put(cdb *d, uint64_t key, const void *val, uint32_t len) {
    if (len > d->cfg.max_val || (d->b && len != d->cfg.max_val)) { fprintf(stderr, "cdb: bad value length %u\n", len); abort(); }
    logit(d, WAL_PUT, key, val, len);
    if (d->cap) {
        uint32_t f = sk_touch(d, key, true), i = *find(d, key);
        if (i) { slot *s = S(d, i - 1); memcpy(VAL(s), val, len); s->len = (uint16_t)len; s->dirty = 1; d->s.hits++; return; }
        t_put(d, key, val, len);
        if (!d->replaying && f >= 2 && d->c) admit(d, key, val, len, f);      /* dbt_put does not report its leaf */
        else if (!d->replaying && f >= 2) { uint8_t t[CBT_MAX_VAL]; dbt_get(d->b, key, t); admit(d, key, val, len, f); }
    } else t_put(d, key, val, len);
}
bool cdb_del(cdb *d, uint64_t key) {
    logit(d, WAL_DEL, key, NULL, 0);
    if (d->cap) { uint32_t i = *find(d, key); if (i) { S(d, i - 1)->dirty = 0; evict(d, i - 1); } }
    return d->c ? cbt_del(d->c, key) : dbt_del(d->b, key);
}
typedef struct { cdb *d; cbt_scan_fn fn; void *ctx; } sctx;
static bool scan_c(void *c, uint64_t k, const void *v, uint32_t l) {      /* a cached write is newer than the page */
    sctx *s = (sctx *)c;
    if (s->d->cap && s->d->used) { uint32_t i = *find(s->d, k); if (i && S(s->d, i - 1)->dirty) { slot *q = S(s->d, i - 1); return s->fn(s->ctx, k, VAL(q), q->len); } }
    return s->fn(s->ctx, k, v, l);
}
static bool scan_b(void *c, uint64_t k, const void *v) { return scan_c(c, k, v, ((sctx *)c)->d->cfg.max_val); }
size_t cdb_scan(cdb *d, uint64_t lo, uint64_t hi, cbt_scan_fn fn, void *ctx) {
    sctx s = {d, fn, ctx};
    return d->c ? cbt_scan(d->c, lo, hi, scan_c, &s) : dbt_scan(d->b, lo, hi, scan_b, &s);
}
typedef struct { uint64_t k; uint32_t i; } ks;
static int kcmp(const void *a, const void *b) { uint64_t x = ((const ks *)a)->k, y = ((const ks *)b)->k; return x < y ? -1 : x > y; }
void cdb_flush_cache(cdb *d) {
    if (!d->cap) return;
    ks *v = (ks *)xc(d->used, sizeof *v); size_t n = 0;
    for (uint32_t i = 0; i < d->nslot; i++) if (S(d, i)->on && S(d, i)->dirty) v[n++] = (ks){S(d, i)->key, i};
    qsort(v, n, sizeof *v, kcmp);
    for (size_t i = 0; i < n; i++) write_back(d, S(d, v[i].i));
    free(v);
}
void cdb_checkpoint(cdb *d) {
    cdb_commit(d); cdb_flush_cache(d);
    if (d->c) cbt_checkpoint(d->c, wal_lsn(d->w)); else dbt_checkpoint(d->b);
    wal_truncate(d->w);
}
void cdb_root(cdb *d, uint8_t out[CBT_DIGEST]) { cdb_flush_cache(d); if (d->c) cbt_root(d->c, out); else memset(out, 0, CBT_DIGEST); }

static void redo(void *ctx, int op, uint64_t k, const void *v, uint32_t l) {
    cdb *d = (cdb *)ctx;
    if (op == WAL_PUT) cdb_put(d, k, v, l); else if (op == WAL_DEL) cdb_del(d, k);
}
cdb *cdb_open(const char *path, const cdb_config *cfg, bool create) {
    cdb *d = (cdb *)xc(1, sizeof *d); uint64_t ck = 0;
    d->cfg = *cfg; d->rng = cfg->seed;
    if (d->cfg.sync_every < 1) d->cfg.sync_every = 1;
    if (cfg->tree == CDB_BTREE) {
        d->b = dbt_open(path, cfg->max_val, cfg->budget, false, 1, create);
        dbt_pin_inner(d->b, true); dbt_set_budget(d->b, cfg->budget);
    } else {
        cbt_config c = {0};
        c.rule = cfg->tree == CDB_CANON ? CBT_CANON : CBT_PROLLY; c.seed = cfg->seed; c.max_val = cfg->max_val;
        c.prolly_target = cfg->prolly_target; c.pin_inner = true; c.digests = cfg->digests;
        d->c = cbt_open(path, &c, cfg->budget, create, &ck);
    }
    char *wp = (char *)xc(strlen(path) + 5, 1); strcpy(wp, path); strcat(wp, ".wal");
    d->w = wal_open(wp, create); if (!d->w) { fprintf(stderr, "cdb: cannot open %s\n", wp); abort(); }
    free(wp);
    /* The B+-tree checkpoint keeps no log position; replaying the whole
     * remaining log over it is still correct, since puts and deletes are
     * idempotent and the log ends with every key's latest state. */
    if (!create) { d->replaying = true; wal_replay(d->w, ck, redo, d); d->replaying = false; }
    if (cfg->cache_share > 0) cache_init(d);
    ns_reset_stats(cdb_store(d));
    return d;
}
void cdb_crash(cdb *d) {
    if (d->c) cbt_close(d->c); else dbt_crash(d->b);
    wal_close(d->w);
    for (uint32_t i = 0; i < d->nslot / CHUNK; i++) free(d->chunk[i]);
    free(d->chunk); free(d->idx); free(d->fre); free(d->sk); free(d->pg); free(d);
}
void cdb_close(cdb *d) { cdb_checkpoint(d); cdb_crash(d); }
size_t cdb_dram_bytes(const cdb *d) { return d->bytes + (d->c ? cbt_dram_bytes(d->c) : dbt_dram_bytes(d->b)); }
size_t cdb_cached(const cdb *d) { return d->used; }
nstore *cdb_store(cdb *d) { return d->c ? cbt_store(d->c) : dbt_store(d->b); }
cbt *cdb_cbt(cdb *d) { return d->c; }
const cdb_stats *cdb_get_stats(const cdb *d) { return &d->s; }
uint64_t cdb_log_bytes(const cdb *d) { return wal_bytes(d->w); }
