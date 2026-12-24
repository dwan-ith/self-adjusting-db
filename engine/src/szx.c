/* szx.c — stratified zip tree with key-only inner levels and a frontier
 * record tier. See szx.h for the design. */
#include "szx.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SK_ROWS    4
#define VICTIMS    8
#define META_MAGIC 0x535A5831u          /* "SZX1" */
#define LEAF       0x80000000u          /* child-reference flag: the child is a leaf */

typedef uint32_t ref_t;                 /* node id | LEAF */
static inline nid_t ID(ref_t r) { return r & ~LEAF; }
static inline bool ISLEAF(ref_t r) { return (r & LEAF) != 0; }

/* node: [hdr][keys u64 x cap][inner: child ref x (cap+1) | leaf: values x cap] */
typedef struct { uint16_t n, cap; uint8_t level, pad[3]; } xhdr;

/* frontier record tier: per leaf, a sorted bucket of hot record copies */
typedef struct { uint64_t key; uint32_t hidx; uint16_t ep; uint8_t lc, dirty; } hent;
typedef struct { uint16_t n, cap; uint32_t pad; } hbkt;          /* + hent[cap] + vals[cap] */
typedef struct { nid_t id; uint32_t pad; hbkt *b; } hslot;

struct szx {
    nstore *ns;
    wal *w;
    szx_config cfg;
    ref_t root;
    size_t size;
    bool replaying;
    int unsynced;
    /* record tier */
    hslot *hm; size_t hm_cap, hm_n;      /* leaf id -> bucket (open addressing) */
    uint64_t *hk; size_t nhk, cap_hk;    /* hot keys, for victim sampling        */
    size_t hot_cap, hot_count, hot_bytes;
    double hot_share;
    /* frequency */
    uint8_t *sk; size_t skw;             /* count-min of Morris counters        */
    uint64_t *dk; size_t dkbits;         /* doorkeeper Bloom filter             */
    uint8_t *lh; size_t lh_n;            /* per-leaf Morris heat counters       */
    uint8_t *lq;                         /* per-leaf heat of accesses that READ the leaf */
    int tau_q;                           /* rank_tier threshold, quarter-doublings per byte */
    int rec_q;                           /* 4 log2(bytes of one hot record)     */
    uint16_t epoch;
    uint64_t epoch_len, epoch_left;
    uint64_t incr_thr[256];
    uint8_t res_shift, floor_est;
    int kappa_q;                         /* 4 log2(kappa); < 0 = density test off */
    uint64_t rng, ops_since_budget;
    uint8_t *tmpv;
    nid_t last_leaf; int last_n;
    szx_stats st;
};

typedef struct {
    uint32_t magic, vsize, band, leaf_band;
    uint64_t seed, size;
    uint32_t root, pad;
} szx_meta;

/* ---------------- node layout ---------------- */

static inline xhdr *H(void *x) { return (xhdr *)x; }
static inline uint64_t *K(void *x) { return (uint64_t *)((char *)x + 8); }
static inline ref_t *CH(void *x) { return (ref_t *)(K(x) + H(x)->cap); }
static inline uint8_t *LV(void *x) { return (uint8_t *)(K(x) + H(x)->cap); }
#define VAL(db, x, i) (LV(x) + (size_t)(i) * (db)->cfg.vsize)

static inline uint32_t nbytes(const szx *db, bool leaf, uint32_t cap) {
    return leaf ? 8 + cap * (8 + db->cfg.vsize) : 8 + 8 * cap + 4 * (cap + 1);
}
static inline size_t len2(const szx *db, bool leaf, uint32_t n) {
    return leaf ? (size_t)n * db->cfg.vsize : ((size_t)n + 1) * 4;
}

static void *set_cap(szx *db, nid_t id, void *x, uint32_t nc) {
    bool leaf = H(x)->level == 0;
    uint32_t oc = H(x)->cap, n = H(x)->n;
    if (nc == oc) return x;
    if (nc < oc) {
        memmove((char *)x + 8 + 8 * (size_t)nc, (char *)x + 8 + 8 * (size_t)oc, len2(db, leaf, n));
        H(x)->cap = (uint16_t)nc;
        return ns_resize(db->ns, id, nbytes(db, leaf, nc));
    }
    x = ns_resize(db->ns, id, nbytes(db, leaf, nc));
    memmove((char *)x + 8 + 8 * (size_t)nc, (char *)x + 8 + 8 * (size_t)oc, len2(db, leaf, n));
    H(x)->cap = (uint16_t)nc;
    return x;
}
static void *reserve(szx *db, nid_t id, void *x, uint32_t need) {
    if (need <= H(x)->cap) return x;
    uint32_t nc = need + need / 8 + 1;
    if (nc > 65535) nc = 65535;
    return set_cap(db, id, x, nc);
}
static void *fit(szx *db, nid_t id, void *x) {
    uint32_t n = H(x)->n;
    if (H(x)->cap > n + n / 4 + 4) return set_cap(db, id, x, n + n / 8 + 1 < 2 ? 2 : n + n / 8 + 1);
    return x;
}

/* inner nodes get the top GCLOCK weight: they outlive leaves in the cache */
static void *fx(szx *db, ref_t r) {
    nid_t id = ID(r);
    bool cached = ns_is_cached(db->ns, id);
    unsigned w = 7;
    if (ISLEAF(r)) {
        /* rank_tier: a leaf's clock weight follows its read heat (one extra
         * sweep per two doublings), so the page cache keeps the high ranks */
        w = 1;
        if (db->cfg.rank_tier && id < db->lh_n) { unsigned q = db->lq[id] / 8u; w = 1 + (q > 6 ? 6 : q); }
    }
    void *x = ns_fix_w(db->ns, id, w);
    db->st.nodes_visited++;
    if (!cached) { unsigned l = H(x)->level; db->st.miss_by_level[l < 15 ? l : 15]++; }
    return x;
}

static ref_t node_new(szx *db, uint8_t level, uint32_t cap, void **out) {
    if (cap < 2) cap = 2;
    void *x;
    nid_t id = ns_alloc(db->ns, nbytes(db, level == 0, cap), &x);
    if (id & LEAF) { fprintf(stderr, "szx: node id space exhausted\n"); abort(); }
    H(x)->n = 0; H(x)->cap = (uint16_t)cap; H(x)->level = level;
    if (level) CH(x)[0] = 0;
    if (level && db->cfg.pin_inner) ns_set_resident(db->ns, id, true);
    *out = x;
    return id | (level ? 0 : LEAF);
}

static inline int lbound(const uint64_t *k, int n, uint64_t key) {   /* first k >= key */
    int lo = 0, len = n;
    while (len > 0) {
        int half = len >> 1;
        if (k[lo + half] < key) { lo += half + 1; len -= half + 1; }
        else len = half;
    }
    return lo;
}
static inline int ubound(const uint64_t *k, int n, uint64_t key) {   /* first k > key */
    int lo = 0, len = n;
    while (len > 0) {
        int half = len >> 1;
        if (k[lo + half] <= key) { lo += half + 1; len -= half + 1; }
        else len = half;
    }
    return lo;
}

/* ---------------- ranks ---------------- */

static uint64_t mix(uint64_t z) {
    z += 0x9E3779B97F4A7C15ull;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
static uint64_t rnd(szx *db) { return mix(db->rng++); }

static uint8_t level_of(const szx *db, uint64_t key) {
    uint64_t x = mix(key ^ db->cfg.seed);
    unsigned g = 0;
    while ((x & 1u) && g < 63) { g++; x >>= 1; }
    unsigned lb = db->cfg.leaf_band;
    return (uint8_t)(g < lb ? 0 : 1 + (g - lb) / db->cfg.band);
}

/* root-to-leaf descent through the (DRAM-cached) inner levels */
static ref_t descend(szx *db, uint64_t key) {
    ref_t r = db->root;
    while (!ISLEAF(r)) { void *x = fx(db, r); r = CH(x)[ubound(K(x), H(x)->n, key)]; }
    return r;
}

/* ---------------- frontier map: leaf id -> bucket ---------------- */

static inline size_t hslot_of(nid_t id, size_t mask) {
    return (size_t)(((uint64_t)id * 0x9E3779B97F4A7C15ull) >> 40) & mask;
}
static hbkt *hm_get(const szx *db, nid_t id) {
    if (!db->hm_n) return NULL;
    size_t m = db->hm_cap - 1;
    for (size_t i = hslot_of(id, m);; i = (i + 1) & m) {
        if (db->hm[i].id == id) return db->hm[i].b;
        if (!db->hm[i].id) return NULL;
    }
}
static void hm_put_raw(hslot *t, size_t cap, nid_t id, hbkt *b) {
    size_t m = cap - 1;
    for (size_t i = hslot_of(id, m);; i = (i + 1) & m)
        if (!t[i].id || t[i].id == id) { t[i].id = id; t[i].b = b; return; }
}
static void hm_set(szx *db, nid_t id, hbkt *b) {
    if (2 * (db->hm_n + 1) > db->hm_cap) {
        size_t nc = db->hm_cap ? 2 * db->hm_cap : 64;
        hslot *t = (hslot *)calloc(nc, sizeof *t);
        if (!t) abort();
        for (size_t i = 0; i < db->hm_cap; i++) if (db->hm[i].id) hm_put_raw(t, nc, db->hm[i].id, db->hm[i].b);
        free(db->hm); db->hm = t; db->hm_cap = nc;
    }
    size_t m = db->hm_cap - 1;
    for (size_t i = hslot_of(id, m);; i = (i + 1) & m) {
        if (db->hm[i].id == id) { db->hm[i].b = b; return; }
        if (!db->hm[i].id) { db->hm[i].id = id; db->hm[i].b = b; db->hm_n++; return; }
    }
}
static void hm_del(szx *db, nid_t id) {
    if (!db->hm_n) return;
    size_t m = db->hm_cap - 1, i = hslot_of(id, m);
    while (db->hm[i].id != id) { if (!db->hm[i].id) return; i = (i + 1) & m; }
    for (size_t j = i;;) {                               /* backward-shift deletion */
        j = (j + 1) & m;
        if (!db->hm[j].id) break;
        size_t k = hslot_of(db->hm[j].id, m);
        bool movable = (j > i) ? (k <= i || k > j) : (k <= i && k > j);
        if (movable) { db->hm[i] = db->hm[j]; i = j; }
    }
    db->hm[i].id = 0; db->hm[i].b = NULL;
    db->hm_n--;
}

static inline hent *BE(hbkt *b) { return (hent *)(b + 1); }
static inline uint8_t *BV(const szx *db, hbkt *b) { (void)db; return (uint8_t *)(BE(b) + b->cap); }
static inline size_t bk_bytes(const szx *db, uint32_t cap) {
    return sizeof(hbkt) + cap * (sizeof(hent) + db->cfg.vsize) + 16;   /* + malloc header */
}
static hbkt *bk_resize(szx *db, hbkt *b, uint32_t nc) {
    uint32_t vs = db->cfg.vsize;
    hbkt *nb = (hbkt *)malloc(sizeof(hbkt) + nc * (sizeof(hent) + vs));
    if (!nb) abort();
    nb->cap = (uint16_t)nc; nb->n = 0;
    if (b) {
        nb->n = b->n;
        memcpy(BE(nb), BE(b), b->n * sizeof(hent));
        memcpy(BV(db, nb), BV(db, b), (size_t)b->n * vs);
        db->hot_bytes -= bk_bytes(db, b->cap);
        free(b);
    }
    db->hot_bytes += bk_bytes(db, nc);
    return nb;
}
static void bk_free(szx *db, hbkt *b) { db->hot_bytes -= bk_bytes(db, b->cap); free(b); }
static int bk_lb(hbkt *b, uint64_t key) {
    int lo = 0, len = b->n;
    hent *e = BE(b);
    while (len > 0) {
        int half = len >> 1;
        if (e[lo + half].key < key) { lo += half + 1; len -= half + 1; }
        else len = half;
    }
    return lo;
}
static int bk_find(hbkt *b, uint64_t key) {
    int i = bk_lb(b, key);
    return i < b->n && BE(b)[i].key == key ? i : -1;
}

/* ---------------- counters ---------------- */

static inline uint8_t lc_eff(const szx *db, const hent *e) {
    uint32_t dec = (uint32_t)(uint16_t)(db->epoch - e->ep) << db->res_shift;
    return dec >= e->lc ? 0 : (uint8_t)(e->lc - dec);
}
static inline size_t sk_cell(const szx *db, uint64_t key, unsigned row) {
    uint64_t h = key * 0x9E3779B97F4A7C15ull + (row + 1) * 0xD6E8FEB86659FD93ull;
    h ^= h >> 32; h *= 0xD6E8FEB86659FD93ull; h ^= h >> 32;
    return (size_t)row * db->skw + (size_t)(h & (db->skw - 1));
}
static uint8_t sk_est(const szx *db, uint64_t key) {
    unsigned m = 255;
    for (unsigned r = 0; r < SK_ROWS; r++) { unsigned v = db->sk[sk_cell(db, key, r)]; if (v < m) m = v; }
    return (uint8_t)m;
}
static void sk_raise(szx *db, uint64_t key, unsigned c) {
    if (c > 255) c = 255;
    for (unsigned r = 0; r < SK_ROWS; r++) {
        uint8_t *v = &db->sk[sk_cell(db, key, r)];
        if (*v < c) *v = (uint8_t)c;
    }
}
static bool dk_seen_or_set(szx *db, uint64_t key) {
    if (!db->dk) return true;
    uint64_t h = mix(key ^ 0xD00Bull);
    size_t a = (size_t)(h & (db->dkbits - 1)), b = (size_t)((h >> 32) & (db->dkbits - 1));
    bool seen = (db->dk[a >> 6] >> (a & 63) & 1) && (db->dk[b >> 6] >> (b & 63) & 1);
    db->dk[a >> 6] |= 1ull << (a & 63);
    db->dk[b >> 6] |= 1ull << (b & 63);
    return seen;
}
static void lh_ensure(szx *db, nid_t id) {
    if (id < db->lh_n) return;
    size_t n = db->lh_n ? db->lh_n : 1024;
    while (n <= id) n *= 2;
    db->lh = (uint8_t *)realloc(db->lh, n);
    db->lq = (uint8_t *)realloc(db->lq, n);
    if (!db->lh || !db->lq) abort();
    memset(db->lh + db->lh_n, 0, n - db->lh_n);
    memset(db->lq + db->lh_n, 0, n - db->lh_n);
    db->lh_n = n;
}

/* ---------------- DRAM accounting ---------------- */

static size_t side_fixed(const szx *db) {
    return ns_overhead_bytes(db->ns) + SK_ROWS * db->skw + db->dkbits / 8 + db->cap_hk * 8
         + 2 * db->lh_n + db->hm_cap * sizeof(hslot) + sizeof(szx);
}
static void refresh_budget(szx *db) {
    size_t side = side_fixed(db) + db->hot_bytes;
    ns_set_budget(db->ns, db->cfg.budget > side ? db->cfg.budget - side : 0);
}

/* ---------------- hot keys ---------------- */

static hent *hot_lookup(szx *db, uint64_t key, nid_t *leaf, hbkt **bo, int *io) {
    nid_t l = ID(descend(db, key));
    hbkt *b = hm_get(db, l);
    int i = b ? bk_find(b, key) : -1;
    if (leaf) *leaf = l;
    if (bo) *bo = b;
    if (io) *io = i;
    return i >= 0 ? &BE(b)[i] : NULL;
}
static uint32_t hot_add(szx *db, uint64_t key) {
    if (db->nhk == db->cap_hk) {
        db->cap_hk = db->cap_hk ? 2 * db->cap_hk : 1024;
        db->hk = (uint64_t *)realloc(db->hk, db->cap_hk * sizeof *db->hk);
        if (!db->hk) abort();
    }
    db->hk[db->nhk] = key;
    return (uint32_t)db->nhk++;
}
static void hot_del(szx *db, uint32_t pos) {
    uint64_t last = db->hk[--db->nhk];
    if (pos != db->nhk) {
        db->hk[pos] = last;
        hent *e = hot_lookup(db, last, NULL, NULL, NULL);
        if (e) e->hidx = pos;
    }
}

/* remove entry i of leaf's bucket b (no write-back) */
static void bk_remove(szx *db, nid_t leaf, hbkt *b, int i) {
    uint32_t vs = db->cfg.vsize;
    uint32_t pos = BE(b)[i].hidx;
    int n = b->n;
    memmove(BE(b) + i, BE(b) + i + 1, (size_t)(n - i - 1) * sizeof(hent));
    memmove(BV(db, b) + (size_t)i * vs, BV(db, b) + (size_t)(i + 1) * vs, (size_t)(n - i - 1) * vs);
    b->n--;
    if (!b->n) { bk_free(db, b); hm_del(db, leaf); }
    else if (b->cap > 4 && (uint32_t)b->n * 4 < b->cap) hm_set(db, leaf, bk_resize(db, b, b->cap / 2));
    db->hot_count--;
    hot_del(db, pos);                         /* after the bucket is consistent */
}

static void promote(szx *db, nid_t leaf, uint64_t key, const void *val, uint8_t c) {
    uint32_t vs = db->cfg.vsize;
    hbkt *b = hm_get(db, leaf);
    if (!b) b = bk_resize(db, NULL, 2);
    else if (b->n == b->cap) b = bk_resize(db, b, (uint32_t)b->cap * 2);
    int i = bk_lb(b, key), n = b->n;
    memmove(BE(b) + i + 1, BE(b) + i, (size_t)(n - i) * sizeof(hent));
    memmove(BV(db, b) + (size_t)(i + 1) * vs, BV(db, b) + (size_t)i * vs, (size_t)(n - i) * vs);
    hent e = {key, 0, db->epoch, c, 0};
    e.hidx = hot_add(db, key);
    BE(b)[i] = e;
    memcpy(BV(db, b) + (size_t)i * vs, val, vs);
    b->n++;
    hm_set(db, leaf, b);
    db->hot_count++;
    db->st.promotions++;
}

/* demote a hot key: write the copy back only if it is dirty */
static void demote(szx *db, uint64_t key) {
    nid_t leaf; hbkt *b; int i;
    hent *e = hot_lookup(db, key, &leaf, &b, &i);
    if (!e) return;
    uint8_t vc = lc_eff(db, e);
    if (e->dirty) {
        void *x = fx(db, leaf | LEAF);
        int j = lbound(K(x), H(x)->n, key);
        if (j < H(x)->n && K(x)[j] == key) {
            memcpy(VAL(db, x, j), BV(db, b) + (size_t)i * db->cfg.vsize, db->cfg.vsize);
            ns_dirty(db->ns, leaf);
        }
        db->st.writebacks++;
    }
    bk_remove(db, leaf, b, i);
    db->st.demotions++;
    sk_raise(db, key, vc);                    /* hand its count back to the sketch */
}

static uint64_t pick_victim(szx *db, unsigned *best_out) {
    uint64_t victim = 0; unsigned best = 256;
    for (int v = 0; v < VICTIMS; v++) {
        uint64_t k = db->hk[rnd(db) % db->nhk];
        hent *e = hot_lookup(db, k, NULL, NULL, NULL);
        unsigned c = e ? lc_eff(db, e) : 0;
        if (c < best) { best = c; victim = k; }
    }
    *best_out = best;
    return victim;
}

/* rank_tier: a free promotion needs DRAM that is not pinned or fixed cost;
 * keep a floor for the leaf being read and a few in flight */
static bool rank_room(szx *db) {
    size_t used = side_fixed(db) + ns_pinned_bytes(db->ns) + db->hot_bytes + (64u << 10);
    return used + (size_t)(sizeof(hent) + db->cfg.vsize) * 2 <= db->cfg.budget;
}

static void try_admit(szx *db, nid_t leaf, uint64_t key, const void *val, uint8_t c) {
    if (db->hot_count < db->hot_cap && (!db->cfg.rank_tier || rank_room(db))) {
        promote(db, leaf, key, val, c);
        if ((db->hot_count & 255) == 0) refresh_budget(db);
        return;
    }
    if (c <= db->floor_est || !db->nhk) return;
    db->st.admission_tests++;
    unsigned best;
    uint64_t victim = pick_victim(db, &best);
    db->floor_est = (uint8_t)(best > 255 ? 255 : best);
    if (c <= best + (1u << db->res_shift) / 2) return;      /* hysteresis */
    memcpy(db->tmpv, val, db->cfg.vsize);    /* val may point into a leaf */
    demote(db, victim);
    promote(db, leaf, key, db->tmpv, c);
}

static inline int lg4(unsigned n) { return (int)lrint(4.0 * log2((double)n)); }

/* every access to a leaf's records counts toward the leaf's heat, also
 * those served from the record tier: the density test compares a record
 * with ALL of its leaf-mates, or promotions would cascade through a leaf */
static void leaf_heat(szx *db, nid_t leaf) {
    lh_ensure(db, leaf);
    uint8_t cl = db->lh[leaf];
    if (cl < 255 && rnd(db) < db->incr_thr[cl]) db->lh[leaf] = (uint8_t)(cl + 1);
}

/* an access that reached leaf `leaf` (n records) for a cold key */
static void access_cold(szx *db, nid_t leaf, unsigned n, uint64_t key, const void *val) {
    leaf_heat(db, leaf);
    uint8_t cq = db->lq[leaf];
    if (cq < 255 && rnd(db) < db->incr_thr[cq]) db->lq[leaf] = (uint8_t)(cq + 1);
    uint8_t cl = db->lh[leaf];
    if (!db->hot_cap || !dk_seen_or_set(db, key)) return;
    uint8_t c = sk_est(db, key);
    if (c < 255 && rnd(db) < db->incr_thr[c]) { c++; sk_raise(db, key, c); }
    if (c < 2) return;
    /* density test: admit only heat concentrated on this record. The leaf
     * counter sees every cold access to the leaf, so f_leaf / n is the mean
     * record heat; in quarter-doublings, c + 4 log2 n > c_leaf + 4 log2 kappa */
    if (db->kappa_q >= 0 && n > 1 && (int)c + lg4(n) <= (int)cl + db->kappa_q) { db->st.density_rejects++; return; }
    /* rank_tier: the record's heat per byte must beat the marginal cached leaf */
    if (db->cfg.rank_tier && (int)c - db->rec_q <= db->tau_q) { db->st.tier_rejects++; return; }
    try_admit(db, leaf, key, val, c);
}

static void access_hot(szx *db, nid_t leaf, hent *e) {
    leaf_heat(db, leaf);
    uint8_t c = lc_eff(db, e);
    if (c < 255 && rnd(db) < db->incr_thr[c]) { e->lc = (uint8_t)(c + 1); e->ep = db->epoch; }
}

static void demote_weakest(szx *db) {
    unsigned best;
    uint64_t victim = pick_victim(db, &best);
    demote(db, victim);
}

/* rank_tier: the threshold is the heat per byte of the coldest of a few
 * sampled cached leaves (the page the cache would give up next) */
static void rank_threshold(szx *db) {
    int qs[16], found = 0;
    for (int t = 0; t < 64 && found < 16; t++) {
            nid_t id = ns_sample_cached(db->ns, rnd(db));
            if (!id) break;
            uint32_t b = ns_bytes(db->ns, id);
            if (!b) continue;
            int q = (int)(id < db->lh_n ? db->lq[id] : 0) - lg4(b);   /* never read since open: 0 */
            qs[found++] = q;
        }
    /* median: the value of a typical page the cache chose to keep */
    for (int i = 1; i < found; i++) for (int j = i; j > 0 && qs[j - 1] > qs[j]; j--) { int t = qs[j]; qs[j] = qs[j - 1]; qs[j - 1] = t; }
    db->tau_q = found ? qs[found / 2] : -(1 << 20);
    db->st.tau_q = db->tau_q;
    /* records that fell below the threshold give their DRAM back */
    for (int v = 0; v < 32 && db->nhk; v++) {
        unsigned c;
        uint64_t victim = pick_victim(db, &c);
        if ((int)c - db->rec_q >= db->tau_q - 4) break;
        demote(db, victim);
        db->st.tier_demotions++;
    }
}

static void rebalance_hot(szx *db) {
    if (db->cfg.rank_tier) { rank_threshold(db); return; }
    if (db->hot_share <= 0) return;
    size_t side = side_fixed(db);
    size_t avail = db->cfg.budget > side ? db->cfg.budget - side : 0;
    size_t target = (size_t)(db->hot_share * (double)avail);
    if (db->hot_count >= 64) {
        double per = (double)db->hot_bytes / (double)db->hot_count;
        size_t cap = (size_t)((double)target / per);
        if (cap > db->hot_cap + db->hot_cap / 16 + 1) cap = db->hot_cap + db->hot_cap / 16 + 1;
        db->hot_cap = cap;
    }
    while (db->hot_count > db->hot_cap && db->nhk) demote_weakest(db);
}

static void tick(szx *db) {
    if (--db->epoch_left == 0) {
        db->epoch++;
        db->epoch_left = db->epoch_len;
        unsigned k = 1u << db->res_shift;                 /* one halving */
        for (size_t i = 0; i < SK_ROWS * db->skw; i++) db->sk[i] = db->sk[i] > k ? (uint8_t)(db->sk[i] - k) : 0;
        for (size_t i = 0; i < db->lh_n; i++) db->lh[i] = db->lh[i] > k ? (uint8_t)(db->lh[i] - k) : 0;
        for (size_t i = 0; i < db->lh_n; i++) db->lq[i] = db->lq[i] > k ? (uint8_t)(db->lq[i] - k) : 0;
        if (db->dk) memset(db->dk, 0, db->dkbits / 8);
        db->floor_est = db->floor_est > k ? (uint8_t)(db->floor_est - k) : 0;
    }
    if (++db->ops_since_budget >= 4096) { db->ops_since_budget = 0; rebalance_hot(db); refresh_budget(db); }
}

/* ---------------- structure: split (unzip) / merge (zip) ---------------- */

static void set_slot(szx *db, nid_t owner, int idx, ref_t v) {
    if (!owner) { db->root = v; return; }
    void *o = fx(db, owner);
    CH(o)[idx] = v;
    ns_dirty(db->ns, owner);
}

/* move the hot copies with key >= split key from leaf a's bucket to leaf b's */
static void bk_split(szx *db, nid_t a, nid_t b, uint64_t key) {
    hbkt *ba = hm_get(db, a);
    if (!ba) return;
    int i = bk_lb(ba, key), n = ba->n, m = n - i;
    if (m == 0) return;
    uint32_t vs = db->cfg.vsize;
    hbkt *nb = bk_resize(db, NULL, (uint32_t)(m < 2 ? 2 : m));
    memcpy(BE(nb), BE(ba) + i, (size_t)m * sizeof(hent));
    memcpy(BV(db, nb), BV(db, ba) + (size_t)i * vs, (size_t)m * vs);
    nb->n = (uint16_t)m;
    hm_set(db, b, nb);
    ba->n = (uint16_t)i;
    if (!i) { bk_free(db, ba); hm_del(db, a); }
}
static void bk_concat(szx *db, nid_t a, nid_t b) {        /* b's copies all follow a's */
    hbkt *bb = hm_get(db, b);
    if (!bb) return;
    hm_del(db, b);
    hbkt *ba = hm_get(db, a);
    if (!ba) { hm_set(db, a, bb); return; }
    uint32_t vs = db->cfg.vsize;
    int an = ba->n, bn = bb->n;
    if ((uint32_t)(an + bn) > ba->cap) ba = bk_resize(db, ba, (uint32_t)(an + bn));
    memcpy(BE(ba) + an, BE(bb), (size_t)bn * sizeof(hent));
    memcpy(BV(db, ba) + (size_t)an * vs, BV(db, bb), (size_t)bn * vs);
    ba->n = (uint16_t)(an + bn);
    bk_free(db, bb);
    hm_set(db, a, ba);
}

static void split(szx *db, ref_t r, uint64_t key, ref_t *L, ref_t *R) {
    uint32_t vs = db->cfg.vsize;
    void *x = fx(db, r);
    int n = H(x)->n;
    if (ISLEAF(r)) {
        int j = lbound(K(x), n, key), rn = n - j;
        void *y;
        ref_t rr = node_new(db, 0, (uint32_t)rn, &y);
        H(y)->n = (uint16_t)rn;
        memcpy(K(y), K(x) + j, (size_t)rn * 8);
        memcpy(VAL(db, y, 0), VAL(db, x, j), (size_t)rn * vs);
        H(x)->n = (uint16_t)j;
        ns_dirty(db->ns, ID(r));
        fit(db, ID(r), x);
        bk_split(db, ID(r), ID(rr), key);
        lh_ensure(db, ID(rr)); lh_ensure(db, ID(r));
        db->lh[ID(rr)] = db->lh[ID(r)];
        db->lq[ID(rr)] = db->lq[ID(r)];
        *L = r; *R = rr;
        return;
    }
    int i = ubound(K(x), n, key);
    ref_t cl, cr;
    split(db, CH(x)[i], key, &cl, &cr);
    if (i == 0) { CH(x)[0] = cr; ns_dirty(db->ns, ID(r)); *L = cl; *R = r; return; }
    if (i == n) { CH(x)[n] = cl; ns_dirty(db->ns, ID(r)); *L = r; *R = cr; return; }
    int rn = n - i;
    void *y;
    ref_t rr = node_new(db, H(x)->level, (uint32_t)rn, &y);
    H(y)->n = (uint16_t)rn;
    memcpy(K(y), K(x) + i, (size_t)rn * 8);
    CH(y)[0] = cr;
    memcpy(CH(y) + 1, CH(x) + i + 1, (size_t)rn * sizeof(ref_t));
    H(x)->n = (uint16_t)i;
    CH(x)[i] = cl;
    ns_dirty(db->ns, ID(r));
    fit(db, ID(r), x);
    *L = r; *R = rr;
}

static ref_t merge(szx *db, ref_t a, ref_t b) {
    uint32_t vs = db->cfg.vsize;
    void *xa = fx(db, a), *xb = fx(db, b);
    unsigned la = H(xa)->level, lb = H(xb)->level;
    if (la > lb) {
        int n = H(xa)->n;
        ref_t c = merge(db, CH(xa)[n], b);
        CH(xa)[n] = c; ns_dirty(db->ns, ID(a));
        return a;
    }
    if (lb > la) {
        ref_t c = merge(db, a, CH(xb)[0]);
        CH(xb)[0] = c; ns_dirty(db->ns, ID(b));
        return b;
    }
    uint16_t an = H(xa)->n, bn = H(xb)->n;
    if (la == 0) {                                         /* two leaves */
        xa = reserve(db, ID(a), xa, (uint32_t)an + bn);
        memcpy(K(xa) + an, K(xb), (size_t)bn * 8);
        memcpy(VAL(db, xa, an), VAL(db, xb, 0), (size_t)bn * vs);
        H(xa)->n = (uint16_t)(an + bn);
        ns_dirty(db->ns, ID(a));
        bk_concat(db, ID(a), ID(b));
        lh_ensure(db, ID(a)); lh_ensure(db, ID(b));
        if (db->lh[ID(b)] > db->lh[ID(a)]) db->lh[ID(a)] = db->lh[ID(b)];
        db->lh[ID(b)] = 0;
        if (db->lq[ID(b)] > db->lq[ID(a)]) db->lq[ID(a)] = db->lq[ID(b)];
        db->lq[ID(b)] = 0;
        ns_free(db->ns, ID(b));
        return a;
    }
    ref_t mid = merge(db, CH(xa)[an], CH(xb)[0]);
    xa = reserve(db, ID(a), xa, (uint32_t)an + bn);
    memcpy(K(xa) + an, K(xb), (size_t)bn * 8);
    CH(xa)[an] = mid;
    memcpy(CH(xa) + an + 1, CH(xb) + 1, (size_t)bn * sizeof(ref_t));
    H(xa)->n = (uint16_t)(an + bn);
    ns_dirty(db->ns, ID(a));
    ns_free(db->ns, ID(b));
    return a;
}

/* make key a separator of level lvl >= 1: unzip the paths below it */
static void sep_insert(szx *db, uint64_t key, uint8_t lvl) {
    nid_t owner = 0; int oidx = 0;
    ref_t x = db->root;
    void *xb = NULL;
    while (!ISLEAF(x)) {
        xb = fx(db, x);
        if (H(xb)->level <= lvl) break;
        int i = ubound(K(xb), H(xb)->n, key);
        owner = ID(x); oidx = i;
        x = CH(xb)[i];
    }
    if (!ISLEAF(x) && H(xb)->level == lvl) {
        int i = ubound(K(xb), H(xb)->n, key);
        ref_t cl, cr;
        split(db, CH(xb)[i], key, &cl, &cr);
        xb = reserve(db, ID(x), xb, (uint32_t)H(xb)->n + 1);
        int n = H(xb)->n;
        memmove(K(xb) + i + 1, K(xb) + i, (size_t)(n - i) * 8);
        memmove(CH(xb) + i + 2, CH(xb) + i + 1, (size_t)(n - i) * sizeof(ref_t));
        K(xb)[i] = key; CH(xb)[i] = cl; CH(xb)[i + 1] = cr;
        H(xb)->n = (uint16_t)(n + 1);
        ns_dirty(db->ns, ID(x));
        return;
    }
    ref_t cl, cr;
    split(db, x, key, &cl, &cr);
    void *yb;
    ref_t y = node_new(db, lvl, 1, &yb);
    H(yb)->n = 1;
    K(yb)[0] = key; CH(yb)[0] = cl; CH(yb)[1] = cr;
    set_slot(db, owner, oidx, y);
}

/* remove separator key from its inner node: zip the two sides together */
static void sep_erase(szx *db, uint64_t key) {
    nid_t owner = 0; int oidx = 0, i = 0;
    ref_t x = db->root;
    void *xb = NULL;
    while (!ISLEAF(x)) {
        xb = fx(db, x);
        int n = H(xb)->n;
        i = lbound(K(xb), n, key);
        if (i < n && K(xb)[i] == key) break;
        owner = ID(x); oidx = i;
        x = CH(xb)[i];
    }
    if (ISLEAF(x)) return;
    ref_t mg = merge(db, CH(xb)[i], CH(xb)[i + 1]);
    int n = H(xb)->n;
    memmove(K(xb) + i, K(xb) + i + 1, (size_t)(n - i - 1) * 8);
    memmove(CH(xb) + i + 1, CH(xb) + i + 2, (size_t)(n - i - 1) * sizeof(ref_t));
    CH(xb)[i] = mg;
    H(xb)->n = (uint16_t)(n - 1);
    ns_dirty(db->ns, ID(x));
    if (H(xb)->n == 0) { ref_t c = CH(xb)[0]; ns_free(db->ns, ID(x)); set_slot(db, owner, oidx, c); }
    else fit(db, ID(x), xb);
}

static void leaf_insert_at(szx *db, ref_t lr, void *x, int j, uint64_t key, const void *val) {
    uint32_t vs = db->cfg.vsize;
    x = reserve(db, ID(lr), x, (uint32_t)H(x)->n + 1);
    int n = H(x)->n;
    memmove(K(x) + j + 1, K(x) + j, (size_t)(n - j) * 8);
    memmove(VAL(db, x, j + 1), VAL(db, x, j), (size_t)(n - j) * vs);
    K(x)[j] = key;
    memcpy(VAL(db, x, j), val, vs);
    H(x)->n = (uint16_t)(n + 1);
    ns_dirty(db->ns, ID(lr));
}

/* ---------------- public API ---------------- */

bool szx_get(szx *db, uint64_t key, void *out) {
    db->st.gets++;
    ref_t lr = descend(db, key);
    nid_t leaf = ID(lr);
    hbkt *b = hm_get(db, leaf);
    bool found = false;
    int i = b ? bk_find(b, key) : -1;
    if (i >= 0) {                                         /* frontier hit: no leaf I/O */
        if (out) memcpy(out, BV(db, b) + (size_t)i * db->cfg.vsize, db->cfg.vsize);
        access_hot(db, leaf, &BE(b)[i]);
        db->st.hot_hits++;
        found = true;
    } else {
        void *x = fx(db, lr);
        int n = H(x)->n, j = lbound(K(x), n, key);
        db->last_leaf = leaf; db->last_n = n;
        if (j < n && K(x)[j] == key) {
            if (out) memcpy(out, VAL(db, x, j), db->cfg.vsize);
            access_cold(db, leaf, (unsigned)n, key, VAL(db, x, j));
            found = true;
        }
    }
    tick(db);
    ns_unfix_all(db->ns);
    return found;
}

static void logged(szx *db, int op, uint64_t key, const void *val) {
    if (!db->w || db->replaying) return;
    wal_append(db->w, op, key, val, op == WAL_PUT ? db->cfg.vsize : 0);
    if (++db->unsynced >= db->cfg.sync_every) { wal_commit(db->w); db->unsynced = 0; }
}

void szx_put(szx *db, uint64_t key, const void *val) {
    uint32_t vs = db->cfg.vsize;
    db->st.puts++;
    logged(db, WAL_PUT, key, val);
    ref_t lr = descend(db, key);
    nid_t leaf = ID(lr);
    hbkt *b = hm_get(db, leaf);
    int i = b ? bk_find(b, key) : -1;
    if (i >= 0) {                                         /* absorbed in DRAM */
        memcpy(BV(db, b) + (size_t)i * vs, val, vs);
        BE(b)[i].dirty = 1;
        access_hot(db, leaf, &BE(b)[i]);
        db->st.hot_hits++;
        tick(db);
        ns_unfix_all(db->ns);
        return;
    }
    void *x = fx(db, lr);
    int n = H(x)->n, j = lbound(K(x), n, key);
    db->last_leaf = leaf; db->last_n = n;
    if (j < n && K(x)[j] == key) {
        memcpy(VAL(db, x, j), val, vs);
        ns_dirty(db->ns, leaf);
        if (!db->replaying) access_cold(db, leaf, (unsigned)n, key, val);
        tick(db);
        ns_unfix_all(db->ns);
        return;
    }
    uint8_t lvl = level_of(db, key);
    if (lvl == 0) { leaf_insert_at(db, lr, x, j, key, val); db->last_leaf = leaf; db->last_n = n + 1; }
    else {
        sep_insert(db, key, lvl);
        ref_t r2 = descend(db, key);
        void *y = fx(db, r2);
        int yn = H(y)->n;
        leaf_insert_at(db, r2, y, lbound(K(y), yn, key), key, val);
        db->last_leaf = ID(r2); db->last_n = yn + 1;
    }
    db->size++;
    tick(db);
    ns_unfix_all(db->ns);
}

bool szx_del(szx *db, uint64_t key) {
    uint32_t vs = db->cfg.vsize;
    db->st.dels++;
    logged(db, WAL_DEL, key, NULL);
    ref_t lr = descend(db, key);
    nid_t leaf = ID(lr);
    void *x = fx(db, lr);
    int n = H(x)->n, j = lbound(K(x), n, key);
    if (j >= n || K(x)[j] != key) { ns_unfix_all(db->ns); return false; }
    hbkt *b = hm_get(db, leaf);
    int i = b ? bk_find(b, key) : -1;
    if (i >= 0) bk_remove(db, leaf, b, i);
    x = fx(db, lr);
    memmove(K(x) + j, K(x) + j + 1, (size_t)(n - j - 1) * 8);
    memmove(VAL(db, x, j), VAL(db, x, j + 1), (size_t)(n - j - 1) * vs);
    H(x)->n = (uint16_t)(n - 1);
    ns_dirty(db->ns, leaf);
    if (level_of(db, key) >= 1) sep_erase(db, key);
    else fit(db, leaf, x);
    db->size--;
    ns_unfix_all(db->ns);
    return true;
}

static bool scan_rec(szx *db, ref_t r, uint64_t lo, uint64_t hi, szx_scan_fn fn, void *ctx, size_t *cnt) {
    void *x = fx(db, r);
    bool go = true;
    int n = H(x)->n;
    if (ISLEAF(r)) {
        uint32_t vs = db->cfg.vsize;
        hbkt *b = hm_get(db, ID(r));
        int bi = b ? bk_lb(b, lo) : 0;
        for (int j = lbound(K(x), n, lo); j < n; j++) {
            uint64_t k = K(x)[j];
            if (k > hi) { go = false; break; }
            const void *v = VAL(db, x, j);
            while (b && bi < b->n && BE(b)[bi].key < k) bi++;
            if (b && bi < b->n && BE(b)[bi].key == k) v = BV(db, b) + (size_t)bi * vs;
            (*cnt)++;
            if (!fn(ctx, k, v)) { go = false; break; }
        }
    } else {
        for (int i = ubound(K(x), n, lo); i <= n; i++) {
            if (i > 0 && K(x)[i - 1] > hi) { go = false; break; }
            if (!scan_rec(db, CH(x)[i], lo, hi, fn, ctx, cnt)) { go = false; break; }
        }
    }
    ns_unfix(db->ns, ID(r));                  /* a long scan must not pin everything */
    return go;
}

size_t szx_scan(szx *db, uint64_t lo, uint64_t hi, szx_scan_fn fn, void *ctx) {
    db->st.scans++;
    size_t cnt = 0;
    scan_rec(db, db->root, lo, hi, fn, ctx, &cnt);
    ns_unfix_all(db->ns);
    return cnt;
}

/* ---------------- open / close / checkpoint ---------------- */

static void build_incr(szx *db) {
    for (int c = 0; c < 256; c++) {
        double e = (double)c / (double)(1u << db->res_shift);
        db->incr_thr[c] = e <= 0 ? UINT64_MAX : e >= 63 ? 0 : (uint64_t)ldexp(exp2(-e), 64);
    }
}

static void replay_apply(void *ctx, int op, uint64_t key, const void *p, uint32_t len) {
    szx *db = (szx *)ctx;
    if (op == WAL_PUT && len == db->cfg.vsize) szx_put(db, key, p);
    else if (op == WAL_DEL) szx_del(db, key);
}

static char *suffixed(const char *p, const char *suf) {
    char *s = (char *)malloc(strlen(p) + strlen(suf) + 1);
    if (!s) abort();
    strcpy(s, p); strcat(s, suf);
    return s;
}

/* pin every inner node of an existing tree (leaves are known by the ref flag) */
static void pin_walk(szx *db, ref_t r) {
    if (ISLEAF(r)) return;
    void *x = fx(db, r);
    ns_set_resident(db->ns, ID(r), true);
    int n = H(x)->n;
    for (int i = 0; i <= n; i++) {
        x = fx(db, r);                         /* stays resident: pinned */
        pin_walk(db, CH(x)[i]);
    }
    ns_unfix(db->ns, ID(r));
}

szx *szx_open(const char *path, const szx_config *cfg, bool create) {
    szx *db = (szx *)calloc(1, sizeof *db);
    if (!db) abort();
    db->cfg = *cfg;
    if (!db->cfg.band) db->cfg.band = 6;
    if (!db->cfg.leaf_band) db->cfg.leaf_band = 5;
    if (db->cfg.sync_every < 1) db->cfg.sync_every = 1;
    if (db->cfg.rank_tier) db->cfg.pin_inner = true;
    db->rec_q = (int)lrint(4.0 * log2((double)(sizeof(hent) + (cfg->vsize ? cfg->vsize : 1)) * 1.15));
    db->kappa_q = cfg->kappa > 0 ? (int)lrint(4.0 * log2(cfg->kappa)) : -1;
    db->res_shift = 2;
    build_incr(db);
    db->rng = cfg->seed ? cfg->seed : 0x5EEDull;
    db->tmpv = (uint8_t *)malloc(cfg->vsize ? cfg->vsize : 1);
    char *dp = suffixed(path, ".db"), *wp = suffixed(path, ".wal");
    void *meta = NULL; size_t ml = 0; uint64_t ck_lsn = 0;
    db->ns = ns_open(dp, cfg->budget, create, &meta, &ml, &ck_lsn);
    if (!db->ns) { free(dp); free(wp); free(db->tmpv); free(db); return NULL; }
    bool have = false;
    if (meta && ml == sizeof(szx_meta)) {
        szx_meta zm; memcpy(&zm, meta, sizeof zm);
        if (zm.magic == META_MAGIC) {
            db->root = zm.root; db->size = zm.size;
            db->cfg.vsize = zm.vsize; db->cfg.band = zm.band; db->cfg.leaf_band = zm.leaf_band;
            db->cfg.seed = zm.seed;
            have = true;
        }
    }
    free(meta);
    if (!have) { void *x; db->root = node_new(db, 0, 2, &x); }
    db->skw = 64;
    db->sk = (uint8_t *)calloc(SK_ROWS * db->skw, 1);
    db->epoch_len = cfg->half_life >= 1 ? (uint64_t)cfg->half_life : 1u << 20;
    db->epoch_left = db->epoch_len;
    ns_unfix_all(db->ns);
    if (cfg->use_wal) {
        db->w = wal_open(wp, create);
        if (!create && db->w) {
            db->replaying = true;
            wal_replay(db->w, ck_lsn, replay_apply, db);
            db->replaying = false;
        }
    }
    free(dp); free(wp);
    if (db->cfg.pin_inner) pin_walk(db, db->root);
    ns_unfix_all(db->ns);
    refresh_budget(db);
    szx_reset_stats(db);
    return db;
}

void szx_set_hot_capacity(szx *db, size_t records) {
    db->hot_cap = records;
    size_t w = 64;
    while (w < 2 * records) w <<= 1;
    if (w != db->skw) {
        free(db->sk);
        db->skw = w;
        db->sk = (uint8_t *)calloc(SK_ROWS * w, 1);
        if (!db->sk) abort();
    }
    size_t bits = 4096;
    while (bits < 40 * (records ? records : 1)) bits <<= 1;
    if (bits != db->dkbits) {
        free(db->dk);
        db->dkbits = bits;
        db->dk = (uint64_t *)calloc(bits / 64, 8);
        if (!db->dk) abort();
    }
    if (!db->cfg.half_life) {
        db->epoch_len = 10 * (records ? records : 1);
        if (db->epoch_len < 4096) db->epoch_len = 4096;
        db->epoch_left = db->epoch_len;
    }
    while (db->hot_count > db->hot_cap && db->nhk) demote_weakest(db);
    refresh_budget(db);
    ns_unfix_all(db->ns);
}

void szx_set_hot_share(szx *db, double share) {
    if (db->cfg.rank_tier) share = 0.9;      /* a cap only: the threshold decides */
    db->hot_share = share;
    size_t side = side_fixed(db);
    size_t avail = db->cfg.budget > side ? db->cfg.budget - side : 0;
    double per = (double)(sizeof(hent) + db->cfg.vsize) * 1.15;
    szx_set_hot_capacity(db, (size_t)(share * (double)avail / per));
}

void szx_checkpoint(szx *db) {
    if (db->w) wal_commit(db->w);
    /* write dirty hot copies into their leaves, so the checkpoint is complete */
    uint32_t vs = db->cfg.vsize;
    for (size_t s = 0; s < db->hm_cap; s++) {
        if (!db->hm[s].id) continue;
        nid_t leaf = db->hm[s].id;
        hbkt *b = db->hm[s].b;
        bool any = false;
        for (int i = 0; i < b->n; i++) if (BE(b)[i].dirty) { any = true; break; }
        if (!any) continue;
        void *x = fx(db, leaf | LEAF);
        for (int i = 0; i < b->n; i++) {
            if (!BE(b)[i].dirty) continue;
            int j = lbound(K(x), H(x)->n, BE(b)[i].key);
            if (j < H(x)->n && K(x)[j] == BE(b)[i].key) memcpy(VAL(db, x, j), BV(db, b) + (size_t)i * vs, vs);
            BE(b)[i].dirty = 0;
            db->st.writebacks++;
        }
        ns_dirty(db->ns, leaf);
        ns_unfix_all(db->ns);
    }
    szx_meta zm = {META_MAGIC, db->cfg.vsize, db->cfg.band, db->cfg.leaf_band, db->cfg.seed, db->size, db->root, 0};
    ns_checkpoint(db->ns, &zm, sizeof zm, db->w ? wal_lsn(db->w) : 0);
    if (db->w) wal_truncate(db->w);
}

void szx_commit(szx *db) { if (db->w) { wal_commit(db->w); db->unsynced = 0; } }

static void free_db(szx *db) {
    ns_close(db->ns);
    if (db->w) wal_close(db->w);
    for (size_t s = 0; s < db->hm_cap; s++) if (db->hm[s].id) free(db->hm[s].b);
    free(db->hm); free(db->hk); free(db->sk); free(db->dk); free(db->lh); free(db->lq); free(db->tmpv);
    free(db);
}
void szx_close(szx *db) { szx_checkpoint(db); free_db(db); }
void szx_crash(szx *db) { free_db(db); }

size_t szx_hot_capacity(const szx *db) { return db->hot_cap; }
size_t szx_hot_count(const szx *db) { return db->hot_count; }
size_t szx_size(const szx *db) { return db->size; }
size_t szx_dram_bytes(const szx *db) { return ns_resident_bytes(db->ns) + side_fixed(db) + db->hot_bytes; }
const szx_stats *szx_get_stats(const szx *db) { return &db->st; }
nstore *szx_store(szx *db) { return db->ns; }
void szx_reset_stats(szx *db) { memset(&db->st, 0, sizeof db->st); ns_reset_stats(db->ns); }

/* ---------------- validation (test only: reads every page) ---------------- */

typedef struct { bool ok; size_t keys, hot, buckets; } vstate;

static void vrec(szx *db, ref_t r, bool hl, uint64_t lo, bool hh, uint64_t hi, unsigned plevel, vstate *v) {
    void *x = fx(db, r);
    int n = H(x)->n;
    if (n > H(x)->cap) v->ok = false;
    if (ISLEAF(r)) {
        if (H(x)->level != 0) v->ok = false;
        if (hl && (n == 0 || K(x)[0] != lo)) v->ok = false;
        for (int j = 0; j < n; j++) {
            uint64_t k = K(x)[j];
            if (j && K(x)[j - 1] >= k) v->ok = false;
            if ((hl && k < lo) || (hh && k >= hi)) v->ok = false;
            if ((j > 0 || !hl) && level_of(db, k) != 0) v->ok = false;
        }
        v->keys += (size_t)n;
        hbkt *b = hm_get(db, ID(r));
        if (b) {
            v->buckets++;
            if (!b->n || b->n > b->cap) v->ok = false;
            for (int i = 0; i < b->n; i++) {
                uint64_t k = BE(b)[i].key;
                if (i && BE(b)[i - 1].key >= k) v->ok = false;
                int j = lbound(K(x), n, k);
                if (j >= n || K(x)[j] != k) v->ok = false;
                if (BE(b)[i].hidx >= db->nhk || db->hk[BE(b)[i].hidx] != k) v->ok = false;
            }
            v->hot += b->n;
        }
    } else {
        unsigned lvl = H(x)->level;
        if (lvl == 0 || lvl >= plevel || n == 0) v->ok = false;
        for (int i = 0; i < n; i++) {
            uint64_t k = K(x)[i];
            if (i && K(x)[i - 1] >= k) v->ok = false;
            if ((hl && k <= lo) || (hh && k >= hi)) v->ok = false;
            if (level_of(db, k) != lvl) v->ok = false;
        }
        for (int i = 0; i <= n; i++) {
            bool cl = i > 0 || hl, ch = i < n || hh;
            vrec(db, CH(x)[i], cl, i > 0 ? K(x)[i - 1] : lo, ch, i < n ? K(x)[i] : hi, lvl, v);
        }
    }
    ns_unfix(db->ns, ID(r));
}

bool szx_validate(szx *db) {
    vstate v = {true, 0, 0, 0};
    vrec(db, db->root, false, 0, false, 0, 1u << 30, &v);
    ns_unfix_all(db->ns);
    return v.ok && v.keys == db->size && v.hot == db->hot_count && v.hot == db->nhk
           && v.buckets == db->hm_n && db->hot_count <= (db->hot_cap ? db->hot_cap : db->hot_count)
           && ns_validate(db->ns);
}

/* ---------------- canonical shape ----------------
 * A digest of the logical tree: levels, keys, values and nesting. Node ids,
 * capacities and file offsets are storage accidents and are left out. Two
 * databases with equal (records, seed, bands) must agree whatever happened
 * to them before. Reads every node; for tests. */
static uint64_t sh_add(uint64_t h, const void *p, size_t n) {
    const uint8_t *b = (const uint8_t *)p;
    while (n >= 8) { uint64_t w; memcpy(&w, b, 8); h = mix(h ^ w); b += 8; n -= 8; }
    uint64_t w = n; if (n) memcpy(&w, b, n);
    return mix(h ^ w ^ ((uint64_t)n << 56));
}
static uint64_t sh_rec(szx *db, ref_t r) {
    void *x = fx(db, r);
    int n = H(x)->n;
    uint64_t h = mix(0x5A5Aull + ((uint64_t)H(x)->level << 32) + (uint64_t)n);
    h = sh_add(h, K(x), (size_t)n * 8);
    if (ISLEAF(r)) {
        uint32_t vs = db->cfg.vsize;
        hbkt *b = hm_get(db, ID(r));
        for (int j = 0; j < n; j++) {
            int i = b ? bk_find(b, K(x)[j]) : -1;       /* the current value may be the hot copy */
            h = sh_add(h, i >= 0 ? (void *)(BV(db, b) + (size_t)i * vs) : (void *)VAL(db, x, j), vs);
        }
    } else for (int i = 0; i <= n; i++) {
        uint64_t c = sh_rec(db, CH(x)[i]);
        h = mix(h ^ c);
    }
    ns_unfix(db->ns, ID(r));
    return h;
}
uint64_t szx_shape_hash(szx *db) {
    uint64_t h = sh_rec(db, db->root);
    ns_unfix_all(db->ns);
    return h;
}
void szx_last_leaf(const szx *db, nid_t *id, int *n) {
    if (id) *id = db->last_leaf;
    if (n)  *n  = db->last_n;
}
bool szx_iter_leaf_buf(const szx *db, const void *buf, szx_scan_fn fn, void *ctx) {
    void *x = (void *)buf;
    if (!x || H(x)->level != 0) return false;
    int n = H(x)->n;
    for (int i = 0; i < n; i++) {
        if (!fn(ctx, K(x)[i], VAL(db, x, i))) break;
    }
    return true;
}
