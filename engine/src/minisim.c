/* minisim.c - see minisim.h */
#include "minisim.h"

#include <stdlib.h>
#include <string.h>

/* The candidate set. 0.95 is the largest record share any static policy uses. */
static const ms_policy POL[MS_NPOL] = {
    {0.00, false}, {0.50, false}, {0.95, false}, {0.95, true}
};

#define MS_WINDOW   1024u  /* sampled accesses per decision window */
#define MS_DECAY    0.90   /* per-window decay of the simulated cost */
#define MS_MARGIN   0.03   /* a challenger must be this much cheaper */
#define MS_WAYS     8u     /* victim = coldest of 8, as in the engine */
#define MS_PAGES    384u   /* enough simulated pages; sample no more than this needs */

/* 12 bytes, set-associative, no index: fp == 0 marks an empty way. */
typedef struct { uint32_t fp, leaf; uint16_t ep; uint8_t c, dirty; } ms_rec;
typedef struct { uint32_t leaf, bytes; uint8_t ref, dirty; } ms_page;

typedef struct {
    ms_rec   *r;  uint32_t nr, sets;
    ms_page  *p;  uint32_t np, pslots, hand;
    uint32_t *pix, pmask;         /* page index: open addressing, 1-based */
    size_t    page_bytes, total, rec_bytes;
    double    win, cost;
} shadow;

struct minisim {
    shadow   s[MS_NPOL];
    unsigned shift, cur;
    double   lr, lw, mass;
    uint32_t in_win;
    uint64_t rng, switches;
    size_t   dram, cacheable;
};

static inline uint64_t mx(uint64_t z) {
    z += 0x9E3779B97F4A7C15ull;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

static void *xcalloc(minisim *m, size_t n, size_t sz) {
    void *p = calloc(n ? n : 1, sz);
    if (!p) abort();
    m->dram += n * sz;
    return p;
}

/* ---- index helpers (linear probing, backward-shift deletion) ---- */
static uint32_t pfind(const shadow *s, uint32_t leaf) {
    uint32_t h = (uint32_t)mx(leaf) & s->pmask;
    while (s->pix[h] && s->p[s->pix[h] - 1].leaf != leaf) h = (h + 1) & s->pmask;
    return h;
}
static void pclear(shadow *s, uint32_t h) {
    for (uint32_t i = h;;) {
        i = (i + 1) & s->pmask;
        if (!s->pix[i]) break;
        uint32_t home = (uint32_t)mx(s->p[s->pix[i] - 1].leaf) & s->pmask;
        if (((i - home) & s->pmask) >= ((i - h) & s->pmask)) { s->pix[h] = s->pix[i]; h = i; }
    }
    s->pix[h] = 0;
}

static void make_room(minisim *m, shadow *s, uint32_t keep) {
    size_t used = (size_t)s->nr * s->rec_bytes;
    size_t cap = s->total > used ? s->total - used : 0;
    while (s->np > 1 && (s->page_bytes > cap || s->np >= s->pslots)) {
        if (s->hand >= s->np) s->hand = 0;
        ms_page *g = &s->p[s->hand];
        if (g->leaf == keep) { s->hand++; continue; }
        if (g->ref) { g->ref--; s->hand++; continue; }
        if (g->dirty) s->win += m->lw;
        s->page_bytes -= g->bytes;
        pclear(s, pfind(s, g->leaf));
        uint32_t last = --s->np;
        if (s->hand != last) {
            uint32_t h = pfind(s, s->p[last].leaf);
            s->p[s->hand] = s->p[last];
            s->pix[h] = s->hand + 1;
        }
    }
}

/* Touch a page: hit is free, miss costs one read. */
static ms_page *touch_page(minisim *m, shadow *s, uint32_t leaf, uint32_t bytes) {
    uint32_t h = pfind(s, leaf);
    if (s->pix[h]) {
        ms_page *g = &s->p[s->pix[h] - 1];
        g->ref = 1;
        return g;
    }
    s->win += m->lr;
    s->page_bytes += bytes;
    make_room(m, s, leaf);
    s->p[s->np] = (ms_page){leaf, bytes, 1, 0};
    s->pix[pfind(s, leaf)] = ++s->np;
    return &s->p[s->np - 1];
}

static uint8_t eff(const ms_rec *r, uint16_t ep) {
    uint32_t age = (uint16_t)(ep - r->ep);
    return age > 7 ? 0 : (uint8_t)(r->c >> age);
}

static void step(minisim *m, unsigned p, uint32_t leaf, uint32_t bytes, uint64_t key,
                 uint8_t freq, uint16_t ep, bool dense_ok, bool wr, bool page_only) {
    shadow *s = &m->s[p];
    ms_rec *way = NULL;
    uint32_t fp = 0;
    if (!page_only && s->sets) {
        uint64_t h = mx(key);
        fp = (uint32_t)(h >> 32) | 1u;
        way = &s->r[(size_t)((uint32_t)h % s->sets) * MS_WAYS];
        for (unsigned i = 0; i < MS_WAYS; i++)
            if (way[i].fp == fp) {
                way[i].c = freq; way[i].ep = ep; way[i].dirty |= wr;
                return;
            }
    }
    ms_page *g = touch_page(m, s, leaf, bytes);
    if (wr) g->dirty = 1;
    if (!way || freq < 2 || (POL[p].gate && !dense_ok)) return;

    unsigned v = 0, vc = 256;
    for (unsigned i = 0; i < MS_WAYS; i++) {
        if (!way[i].fp) { v = i; vc = 0; break; }
        unsigned c = eff(&way[i], ep);
        if (c < vc) { vc = c; v = i; }
    }
    if (freq <= vc) return;
    ms_rec old = way[v];
    way[v] = (ms_rec){fp, leaf, ep, freq, 0};
    if (!old.fp) { s->nr++; make_room(m, s, leaf); }
    else if (old.dirty) touch_page(m, s, old.leaf, bytes)->dirty = 1;
}

minisim *minisim_create(size_t cacheable, size_t rec, size_t max_bytes,
                        double lr, double lw, uint64_t seed) {
    minisim *m = (minisim *)calloc(1, sizeof *m);
    if (!m) abort();
    m->dram = sizeof *m;
    m->lr = lr > 0 ? lr : 1.0;
    m->lw = lw > 0 ? lw : m->lr;
    m->rng = seed;
    m->cacheable = cacheable;
    if (rec < 16) rec = 16;
    /* Smallest shift whose metadata fits max_bytes and whose page count is not wasteful. */
    double shares = 0;
    for (unsigned p = 0; p < MS_NPOL; p++) shares += POL[p].share;
    unsigned sh = 1;
    while (sh < 20 && (((double)(cacheable >> sh) / (double)rec) * shares * sizeof(ms_rec)
                         + (double)(cacheable >> sh) / 2048.0 * MS_NPOL * 24.0 > (double)max_bytes
                       || (cacheable >> sh) / 4096 > MS_PAGES)) sh++;
    m->shift = sh;
    size_t total = cacheable >> sh;
    for (unsigned p = 0; p < MS_NPOL; p++) {
        shadow *s = &m->s[p];
        s->total = total;
        s->rec_bytes = rec;
        s->sets = (uint32_t)(POL[p].share * (double)total / (double)rec / MS_WAYS);
        s->pslots = (uint32_t)(total / 2048 + 8);
        uint32_t b = 16;
        while (b < 2 * s->pslots) b <<= 1;
        s->pmask = b - 1;
        s->r = (ms_rec *)xcalloc(m, (size_t)s->sets * MS_WAYS, sizeof(ms_rec));
        s->p = (ms_page *)xcalloc(m, s->pslots, sizeof(ms_page));
        s->pix = (uint32_t *)xcalloc(m, b, 4);
    }
    m->cur = 1;                       /* start from an even split */
    return m;
}

minisim *minisim_resize(minisim *m, size_t cacheable, size_t rec, size_t max_bytes) {
    minisim *n = minisim_create(cacheable, rec, max_bytes, m->lr, m->lw, m->rng);
    n->cur = m->cur;
    n->switches = m->switches;
    minisim_destroy(m);
    return n;
}
size_t minisim_cacheable(const minisim *m) { return m->cacheable; }

void minisim_destroy(minisim *m) {
    if (!m) return;
    for (unsigned p = 0; p < MS_NPOL; p++) {
        free(m->s[p].r); free(m->s[p].p); free(m->s[p].pix);
    }
    free(m);
}

bool minisim_sampled(const minisim *m, uint32_t leaf) {
    return ((mx(leaf ^ 0x51A3B0ull) >> 7) & ((1ull << m->shift) - 1)) == 0;
}

void minisim_access(minisim *m, uint32_t leaf, uint32_t bytes, uint64_t key, uint8_t freq,
                    uint16_t ep, bool dense_ok, bool wr, bool page_only) {
    if (!bytes) bytes = 4096;
    for (unsigned p = 0; p < MS_NPOL; p++)
        step(m, p, leaf, bytes, key, freq, ep, dense_ok, wr, page_only);
    m->in_win++;
}

bool minisim_decide(minisim *m) {
    if (m->in_win < MS_WINDOW) return false;
    unsigned best = 0;
    for (unsigned p = 0; p < MS_NPOL; p++) {
        m->s[p].cost = m->s[p].cost * MS_DECAY + m->s[p].win;
        m->s[p].win = 0;
        if (m->s[p].cost < m->s[best].cost) best = p;
    }
    m->mass = m->mass * MS_DECAY + m->in_win;
    m->in_win = 0;
    if (best == m->cur || m->s[best].cost >= m->s[m->cur].cost * (1.0 - MS_MARGIN)) return false;
    m->cur = best;
    m->switches++;
    return true;
}

ms_policy minisim_current(const minisim *m) { return POL[m->cur]; }
size_t    minisim_dram_bytes(const minisim *m) { return m ? m->dram : 0; }
unsigned  minisim_shift(const minisim *m) { return m->shift; }
uint64_t  minisim_switches(const minisim *m) { return m->switches; }
double    minisim_cost(const minisim *m, unsigned p, ms_policy *out) {
    if (out) *out = POL[p];
    return m->mass > 0 ? m->s[p].cost / m->mass : 0.0;
}
