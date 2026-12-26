/* minisim.c - see minisim.h */
#include "minisim.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* Legacy 2-way candidate set (frozen for Paper 1 held-out grid). */
static const ms_policy POL2[MS_NPOL] = {
    {0.00, false, 0.00}, {0.50, false, 0.00}, {0.95, false, 0.00}, {0.95, true, 0.00}
};

/* 3-way candidate set on the (records, pages, sidecar digests) simplex. */
static const ms_policy POL3[MS_MAX_POL] = {
    /* dig_share = 0.00 (4 candidates — exact superset of 2-way minisim) */
    {0.00, false, 0.00}, {0.50, false, 0.00}, {0.95, false, 0.00}, {0.95, true, 0.00},
    /* dig_share = 0.05 (4 candidates — clustered/hotspot with active digests) */
    {0.00, false, 0.05}, {0.50, false, 0.05}, {0.95, false, 0.05}, {0.95, true, 0.05},
    /* dig_share = 0.15 (2 candidates) */
    {0.50, false, 0.15}, {0.95, false, 0.15},
    /* dig_share = 0.30 (3 candidates) */
    {0.00, false, 0.30}, {0.50, false, 0.30}, {0.95, false, 0.30},
    /* dig_share = 0.50 (2 candidates) */
    {0.50, false, 0.50}, {0.95, false, 0.50}
};

#define MS_WINDOW   1024u  /* sampled accesses per decision window */
#define MS_DECAY    0.90   /* per-window decay of the simulated cost */
#define MS_MARGIN   0.03   /* a challenger must be this much cheaper */
#define MS_WAYS     8u     /* victim = coldest of 8, as in the engine */
#define MS_PAGES    384u   /* enough simulated pages; sample no more than this needs */
#define MS_DPAGES   128u   /* max simulated sidecar digest pages per candidate */

/* 12 bytes, set-associative, no index: fp == 0 marks an empty way. */
typedef struct { uint32_t fp, leaf; uint16_t ep; uint8_t c, dirty; } ms_rec;
typedef struct { uint32_t leaf, bytes; uint8_t ref, dirty; } ms_page;

typedef struct {
    ms_rec   *r;  uint32_t nr, sets;
    ms_page  *p;  uint32_t np, pslots, hand;
    uint32_t *pix, pmask;         /* page index: open addressing, 1-based */
    size_t    page_bytes, total, rec_bytes;
    /* 3-way sidecar digest miniature GCLOCK cache */
    ms_page  *d;  uint32_t nd, dslots, dhand;
    uint32_t *dix, dmask;
    size_t    dig_bytes, dig_cap;
    double    win, cost;
} shadow;

struct minisim {
    shadow           s[MS_MAX_POL];
    const ms_policy *pol;
    unsigned         npol;
    bool             three_way;
    unsigned         shift, dshift, cur;
    double           lr, lw, mass;
    uint32_t         in_win;
    uint64_t         rng, switches;
    size_t           dram, cacheable;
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

/* ---- page index helpers (linear probing, backward-shift deletion) ---- */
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

/* ---- digest index helpers (3-way mode) ---- */
static uint32_t dfind(const shadow *s, uint32_t sd) {
    uint32_t h = (uint32_t)mx(sd) & s->dmask;
    while (s->dix[h] && s->d[s->dix[h] - 1].leaf != sd) h = (h + 1) & s->dmask;
    return h;
}
static void dclear(shadow *s, uint32_t h) {
    for (uint32_t i = h;;) {
        i = (i + 1) & s->dmask;
        if (!s->dix[i]) break;
        uint32_t home = (uint32_t)mx(s->d[s->dix[i] - 1].leaf) & s->dmask;
        if (((i - home) & s->dmask) >= ((i - h) & s->dmask)) { s->dix[h] = s->dix[i]; h = i; }
    }
    s->dix[h] = 0;
}
static void make_dig_room(minisim *m, shadow *s, uint32_t keep, double scale) {
    while (s->nd > 1 && (s->dig_bytes > s->dig_cap || s->nd >= s->dslots)) {
        if (s->dhand >= s->nd) s->dhand = 0;
        ms_page *g = &s->d[s->dhand];
        if (g->leaf == keep) { s->dhand++; continue; }
        if (g->ref) { g->ref--; s->dhand++; continue; }
        if (g->dirty) s->win += m->lw * scale;
        s->dig_bytes -= g->bytes;
        dclear(s, dfind(s, g->leaf));
        uint32_t last = --s->nd;
        if (s->dhand != last) {
            uint32_t h = dfind(s, s->d[last].leaf);
            s->d[s->dhand] = s->d[last];
            s->dix[h] = s->dhand + 1;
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
    if (!way || freq < 2 || (m->pol[p].gate && !dense_ok)) return;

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

minisim *minisim_create_ex(size_t cacheable, size_t rec, size_t max_bytes,
                           double lr, double lw, uint64_t seed, bool three_way) {
    minisim *m = (minisim *)calloc(1, sizeof *m);
    if (!m) abort();
    m->dram = sizeof *m;
    m->lr = lr > 0 ? lr : 1.0;
    m->lw = lw > 0 ? lw : m->lr;
    m->rng = seed;
    m->cacheable = cacheable;
    m->three_way = three_way;
    m->pol = three_way ? POL3 : POL2;
    m->npol = three_way ? MS_MAX_POL : MS_NPOL;
    if (rec < 16) rec = 16;

    /* Reserve up to 20% of max_bytes for sidecar digest shadows in 3-way mode. */
    size_t rp_max = three_way ? (max_bytes * 4u) / 5u : max_bytes;
    size_t dg_max = three_way ? (max_bytes - rp_max) : 0;

    double shares = 0, pweight = 0, dshares = 0;
    for (unsigned p = 0; p < m->npol; p++) {
        double rem = 1.0 - m->pol[p].dig_share;
        shares += m->pol[p].share * rem;
        pweight += rem;
        dshares += m->pol[p].dig_share;
    }
    unsigned sh = 1;
    while (sh < 20 && (((double)(cacheable >> sh) / (double)rec) * shares * sizeof(ms_rec)
                         + (double)(cacheable >> sh) / 2048.0 * pweight * 24.0 > (double)rp_max
                       || (cacheable >> sh) / 4096 > MS_PAGES)) sh++;
    m->shift = sh;

    unsigned dsh = 0;
    if (three_way) {
        while (dsh < 20 && (((double)(cacheable >> dsh) / 4096.0) * dshares * 28.0 > (double)dg_max
                            || ((cacheable >> dsh) / 4096u) > MS_DPAGES * 2u)) dsh++;
    }
    m->dshift = dsh;

    size_t scaled = cacheable >> sh;
    size_t dscaled = cacheable >> dsh;
    for (unsigned p = 0; p < m->npol; p++) {
        shadow *s = &m->s[p];
        double rem = 1.0 - m->pol[p].dig_share;
        s->total = (size_t)((double)scaled * rem);
        if (s->total < 4096u) s->total = 4096u;
        s->rec_bytes = rec;
        s->sets = (uint32_t)(m->pol[p].share * (double)s->total / (double)rec / MS_WAYS);
        s->pslots = (uint32_t)(s->total / 2048 + 8);
        uint32_t b = 16;
        while (b < 2 * s->pslots) b <<= 1;
        s->pmask = b - 1;
        s->r = (ms_rec *)xcalloc(m, (size_t)s->sets * MS_WAYS, sizeof(ms_rec));
        s->p = (ms_page *)xcalloc(m, s->pslots, sizeof(ms_page));
        s->pix = (uint32_t *)xcalloc(m, b, 4);

        if (three_way && m->pol[p].dig_share > 0.0) {
            s->dig_cap = (size_t)((double)dscaled * m->pol[p].dig_share);
            s->dslots = (uint32_t)(s->dig_cap / 2048u + 8u);
            if (s->dslots > MS_DPAGES + 8u) s->dslots = MS_DPAGES + 8u;
            uint32_t db = 16;
            while (db < 2u * s->dslots) db <<= 1;
            s->dmask = db - 1;
            s->d = (ms_page *)xcalloc(m, s->dslots, sizeof(ms_page));
            s->dix = (uint32_t *)xcalloc(m, db, 4);
        }
    }
    m->cur = 1;                       /* start from 50/50 split with 0% digest pool */
    return m;
}

minisim *minisim_create(size_t cacheable, size_t rec, size_t max_bytes,
                        double lr, double lw, uint64_t seed) {
    return minisim_create_ex(cacheable, rec, max_bytes, lr, lw, seed, false);
}

minisim *minisim_resize(minisim *m, size_t cacheable, size_t rec, size_t max_bytes) {
    minisim *n = minisim_create_ex(cacheable, rec, max_bytes, m->lr, m->lw, m->rng, m->three_way);
    n->cur = m->cur;
    n->switches = m->switches;
    minisim_destroy(m);
    return n;
}
size_t minisim_cacheable(const minisim *m) { return m->cacheable; }

void minisim_destroy(minisim *m) {
    if (!m) return;
    for (unsigned p = 0; p < m->npol; p++) {
        free(m->s[p].r); free(m->s[p].p); free(m->s[p].pix);
        free(m->s[p].d); free(m->s[p].dix);
    }
    free(m);
}

bool minisim_sampled(const minisim *m, uint32_t leaf) {
    return ((mx(leaf ^ 0x51A3B0ull) >> 7) & ((1ull << m->shift) - 1)) == 0;
}

void minisim_access(minisim *m, uint32_t leaf, uint32_t bytes, uint64_t key, uint8_t freq,
                    uint16_t ep, bool dense_ok, bool wr, bool page_only) {
    if (!bytes) bytes = 4096;
    for (unsigned p = 0; p < m->npol; p++)
        step(m, p, leaf, bytes, key, freq, ep, dense_ok, wr, page_only);
    m->in_win++;
}

void minisim_digest_access(minisim *m, uint32_t sd, uint32_t bytes, bool is_write) {
    if (!m || !m->three_way || !sd) return;
    if (m->dshift > 0 && (((mx(sd ^ 0xD16E57ull) >> 7) & ((1ull << m->dshift) - 1)) != 0)) return;
    if (!bytes) bytes = 4096;
    /* Scale simulated digest I/O cost by 2^(dshift - shift) so it matches the 2^-shift
     * sampling rate of leaf/record I/Os in s->win. */
    double scale = ldexp(1.0, (int)m->dshift - (int)m->shift);
    for (unsigned p = 0; p < m->npol; p++) {
        shadow *s = &m->s[p];
        if (!s->d || s->dig_cap < bytes) {
            s->win += (is_write ? m->lw : m->lr) * scale;
            continue;
        }
        uint32_t h = dfind(s, sd);
        if (s->dix[h]) {
            ms_page *g = &s->d[s->dix[h] - 1];
            g->ref = 1;
            if (is_write) g->dirty = 1;
            if (g->bytes != bytes) {
                s->dig_bytes = (s->dig_bytes >= g->bytes ? s->dig_bytes - g->bytes : 0) + bytes;
                g->bytes = bytes;
                make_dig_room(m, s, sd, scale);
            }
            continue;
        }
        if (!is_write) s->win += m->lr * scale;
        s->dig_bytes += bytes;
        make_dig_room(m, s, sd, scale);
        s->d[s->nd] = (ms_page){sd, bytes, 1, is_write ? 1 : 0};
        s->dix[dfind(s, sd)] = ++s->nd;
    }
}

bool minisim_decide(minisim *m) {
    if (m->in_win < MS_WINDOW) return false;
    unsigned best = 0;
    for (unsigned p = 0; p < m->npol; p++) {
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

ms_policy minisim_current(const minisim *m) { return m->pol[m->cur]; }
unsigned  minisim_npol(const minisim *m)    { return m ? m->npol : 0; }
size_t    minisim_dram_bytes(const minisim *m) { return m ? m->dram : 0; }
unsigned  minisim_shift(const minisim *m) { return m->shift; }
uint64_t  minisim_switches(const minisim *m) { return m->switches; }
double    minisim_cost(const minisim *m, unsigned p, ms_policy *out) {
    if (out) *out = m->pol[p];
    return m->mass > 0 ? m->s[p].cost / m->mass : 0.0;
}
