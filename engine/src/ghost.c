/* ghost.c - see ghost.h */
#include "ghost.h"

#include <stdlib.h>
#include <string.h>

#define WAYS 4u
/* FIFO approximated by insertion sequence numbers in a 4-way table: an entry counts as
 * present while fewer than `depth` insertions happened after its own. */
typedef struct { uint32_t fp, seq; } ent;
typedef struct { ent *e; uint32_t sets, seq, cap; size_t unit; } gtab;
struct ghost { gtab r, p; size_t cacheable; double target; bool ackey; };

static uint64_t gmix(uint64_t z) {
    z += 0x9E3779B97F4A7C15ull;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
static void ginit(gtab *t, size_t cap, size_t unit) {
    t->cap = (uint32_t)(cap ? cap : 1);
    t->sets = t->cap / WAYS + 1;
    t->unit = unit;
    t->e = (ent *)calloc((size_t)t->sets * WAYS, sizeof(ent));
    if (!t->e) abort();
}
static ent *gfind(gtab *t, uint64_t k, uint32_t *fp) {
    uint64_t h = gmix(k);
    ent *w = &t->e[(size_t)((uint32_t)h % t->sets) * WAYS];
    *fp = (uint32_t)(h >> 32) | 1u;
    for (unsigned i = 0; i < WAYS; i++) if (w[i].fp == *fp) return &w[i];
    return NULL;
}
static void gput(gtab *t, uint64_t k) {
    uint32_t fp;
    ent *x = gfind(t, k, &fp);
    if (!x) {
        x = &t->e[(size_t)((uint32_t)gmix(k) % t->sets) * WAYS];
        ent *w = x;
        for (unsigned i = 1; i < WAYS && x->fp; i++)
            if (!w[i].fp || t->seq - w[i].seq > t->seq - x->seq) x = &w[i];
    }
    x->fp = fp;
    x->seq = ++t->seq;
}
/* Ghost depth so that live + ghost equals the whole cacheable memory. */
static uint32_t depth(const gtab *t, size_t cacheable, size_t live) {
    return cacheable > live ? (uint32_t)((cacheable - live) / t->unit) : 0;
}
static bool ghit(gtab *t, uint64_t k, uint32_t d) {
    uint32_t fp;
    ent *x = gfind(t, k, &fp);
    if (!x || t->seq - x->seq >= d) return false;
    x->fp = 0;
    return true;
}

ghost *ghost_create(size_t cacheable, size_t rec, bool ackey) {
    ghost *g = (ghost *)calloc(1, sizeof *g);
    if (!g) abort();
    g->cacheable = cacheable;
    ginit(&g->r, cacheable / rec, rec);
    ginit(&g->p, cacheable / 4096, 4096);
    g->ackey = ackey;
    g->target = 0.5 * (double)cacheable;
    return g;
}
void ghost_destroy(ghost *g) { if (g) { free(g->r.e); free(g->p.e); free(g); } }
void ghost_drop_rec(ghost *g, uint64_t key) { gput(&g->r, key); }
void ghost_drop_page(ghost *g, uint32_t leaf) { gput(&g->p, leaf); }

void ghost_miss(ghost *g, uint64_t key, uint32_t leaf, size_t live_rec, size_t live_page) {
    uint32_t dr = depth(&g->r, g->cacheable, live_rec), dp = depth(&g->p, g->cacheable, live_page);
    if (dr > g->r.cap) dr = g->r.cap;
    if (dp > g->p.cap) dp = g->p.cap;
    bool hr = ghit(&g->r, key, dr), hp = ghit(&g->p, leaf, dp);
    /* Either hit would have saved the same read. Its worth per byte is one over the bytes
     * the ghost list stands for, so each hit moves the boundary by a fixed step scaled by
     * the other list's size, as in ARC. */
    double br = (double)dr * (double)g->r.unit + 1.0, bp = (double)dp * (double)g->p.unit + 1.0;
    if (g->ackey) {                      /* AC-Key: step = k * benefit / entry size */
        if (hr) g->target += 4096.0;
        if (hp) g->target -= (double)g->r.unit;
    } else {
        if (hr) g->target += 4096.0 * (bp > br ? bp / br : 1.0);
        if (hp) g->target -= 4096.0 * (br > bp ? br / bp : 1.0);
    }
    double hi = 0.95 * (double)g->cacheable;
    if (g->target < 0) g->target = 0;
    if (g->target > hi) g->target = hi;
}
double ghost_share(const ghost *g) { return g->target / (double)g->cacheable; }
size_t ghost_cacheable(const ghost *g) { return g->cacheable; }
size_t ghost_dram_bytes(const ghost *g) {
    return g ? sizeof *g + ((size_t)g->r.sets + g->p.sets) * WAYS * sizeof(ent) : 0;
}
